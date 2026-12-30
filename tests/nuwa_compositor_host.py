"""python tests/nuwa_compositor_host.py <NativeMetal-after-0009-or-0010>

Applies 0011 only to a temporary copy. Compile the actual staging predicates and
blend setter as C++ with mock encoder state; no Apple SDK, GPU or device needed.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


MM = Path('objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
PATCH = Path(__file__).resolve().parents[1] / 'patches/nativemetal/0011-nuwa-compositor.patch'


def section(text, start, stop):
    i = text.index(start)
    return text[i:text.index(stop, i + len(start))]


def host_source(mm):
    helpers = section(mm, 'static inline uint64_t nm_v2_ubo_stage_cap(', '// D2-P0.2')
    equal = section(mm, 'static inline BOOL nm_v2_f32_bits_eq(', '\n}') + '\n}'
    enc = section(mm, '@implementation NMV2RenderCommandEncoder\n', '\n@end')
    setter = section(enc, '- (void)setBlendColorRed:', '\n}')
    reset = section(enc, '- (void)_resetSubEncoderState {', '\n}')
    reset_call = re.search(r'\[self setBlendColorRed:(\S+) green:(\S+) blue:(\S+) alpha:([^\]]+)\];', reset)
    if not reset_call:
        raise ValueError('parallel replay must restore the blend constant')
    # Check the new predicate runs even on layout-signature hits, independently
    # for the two stages. A mask must describe the last successfully emitted table.
    for stage in ('vs', 'fs'):
        title = stage.capitalize()
        prefix = section(enc, f'if (!_hasEmitted{title}Bindless ||',
                         f'(_last{title}BindlessPso->_{stage}BindlessSig !=')
        guard = (f'nm_v2_short_ubo_grows(_{stage}ShortUboMask, '
                 f'_last{title}BindlessPso->_{stage}UboSlotSizes, pso->_{stage}UboSlotSizes)')
        commit = section(enc[enc.index('nm_v2_batch_commit_draw_bundle('):],
                         f'if (prepared{title}Bindless) {{', '\n    }')
        if (guard not in ' '.join(prefix.split()) or
                f'_{stage}ShortUboMask = shortUboMasks[{int(stage == "fs")}];' not in commit or
                f'_{stage}ShortUboMask = 0u;' not in reset):
            raise ValueError(f'broken {stage} descriptor reuse wiring')
    if ('declUboSz, &packedBytes)' not in enc or
            'uboCapBytes = nm_v2_ubo_stage_cap(declaredUboBytes);' not in mm):
        raise ValueError('missing actual staging length')
    record = section(enc, 'if (packedBytes < sz', 'markWritten(')
    return (CASES.replace('@HELPERS@', helpers + equal)
            .replace('@RECORD@', record)
            .replace('@SETTER@', setter[setter.index('{'):] + '\n}')
            .replace('@RESET@', 'set(' + ','.join(reset_call.groups()) + ');'))


CASES = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
using BOOL = bool;
constexpr bool YES = true;
@HELPERS@
struct Blend {
    bool _ended = false, _slots = true, _blendColorDirty = false;
    float _blendColor[4]{};
    struct Cmd { bool _batch = true; } cmd;
    Cmd *_cmdBuf = &cmd;
    void set(float red, float green, float blue, float alpha) @SETTER@
    void nextChild() { @RESET@ }
};
int main() {
    // Synthetic ring slices: aligned, 4-byte offset, 8-byte offset. Same layout,
    // same buffer; only the new shader's constant struct grows from 16 to 48 B.
    struct Pipeline { bool _fsUsesDescSet1 = true; } pipe;
    Pipeline *_pipeline = &pipe;
    uint32_t have[31]{}, need[31]{};
    have[30] = 16; need[30] = 48;
    for (unsigned offset : {0u, 4u, 8u}) {
        uint32_t shortUboMasks[2]{};
        auto record = [&](unsigned bindlessSlot, unsigned slot, uint64_t sz) {
            uint64_t packedBytes = offset ? std::min(sz, nm_v2_ubo_stage_cap(have[slot])) : sz;
            @RECORD@
            return packedBytes;
        };
        record(0, 30, 16);  // full range; no truncation
        have[2] = need[2] = 8;
        record(1, 2, 128);
        auto bytes = record(1, 30, 128);
        assert(shortUboMasks[0] == 0u);
        assert(shortUboMasks[1] == (offset ? (1u<<30 | 1u<<2) : 0u));
        bool rebind = nm_v2_short_ubo_grows(shortUboMasks[1], have, need);
        assert(rebind == (bytes < 48));
        if (rebind) bytes = nm_v2_ubo_stage_cap(need[30]);
        assert(bytes >= 48);
        assert(!nm_v2_short_ubo_grows(shortUboMasks[1], need, have));
        record(0, 30, 128);
        assert(nm_v2_short_ubo_grows(shortUboMasks[0], have, need) == (offset != 0));
        assert(!(shortUboMasks[0] & (1u << 2)));  // fragment-only slot
        pipe._fsUsesDescSet1 = false;  // unified tables already rebuild on PSO changes
        record(0, 2, 128);
        assert(!(shortUboMasks[0] & (1u << 2)));
        pipe._fsUsesDescSet1 = true;
    }
    for (unsigned a : {0u,1u,16u,17u,262143u,262144u,UINT32_MAX}) {
        const uint64_t cap = a && a < 262144u ? ((a + 15u) / 16u) * 16u : 262144u;
        assert(nm_v2_ubo_stage_cap(a) == cap);
        have[0] = a; need[0] = 0; // unknown size means conservative cap, not empty
        assert(nm_v2_short_ubo_grows(1u, have, need) == (cap < 262144u));
    }
    Blend b;
    b.nextChild(); assert(!b._blendColorDirty);
    b.set(.25f, .5f, .75f, 1.f); b._blendColorDirty = false; // draw consumed it
    b.nextChild(); assert(b._blendColorDirty);
    for (float c : b._blendColor) assert(c == 0.f);
    b.nextChild(); assert(b._blendColorDirty); // empty child must not lose pending reset
    b.set(0.f, 0.f, 0.f, .5f); assert(b._blendColor[3] == .5f);
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('native_metal', type=Path)
    parser.add_argument('--scratch', type=Path)
    args = parser.parse_args()
    base = args.native_metal.resolve()
    original = (base / MM).read_bytes()
    with tempfile.TemporaryDirectory(prefix='nuwa_compositor_', dir=args.scratch or base.parent) as tmp:
        cwd = Path(tmp).resolve()
        src = cwd / MM
        src.parent.mkdir(parents=True)
        src.write_bytes(original)
        env = dict(os.environ, TEMP=str(cwd), TMP=str(cwd), TMPDIR=str(cwd))

        def run(*argv):
            subprocess.run(argv, cwd=cwd, env=env, check=True)

        # The isolated copy has no repository attributes. Preserve LF on Windows
        # without changing Git configuration or weakening the byte-for-byte check.
        apply = ('git', '-c', 'core.autocrlf=false', 'apply', '--whitespace=error-all')
        run(*apply, str(PATCH))
        cpp = host_source(src.read_text(encoding='utf-8'))
        run(*apply, '-R', str(PATCH))
        if src.read_bytes() != original:
            raise ValueError('patch did not reverse cleanly')
        (cwd / 'cases.cpp').write_bytes(cpp.encode())
        exe = cwd / 'cases.exe'
        run(os.getenv('CXX', 'g++'), '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
            'cases.cpp', '-o', str(exe))
        run(str(exe))
    print('PASS: 0011 apply/reverse, staged UBO reuse, parallel blend reset')


if __name__ == '__main__':
    main()
