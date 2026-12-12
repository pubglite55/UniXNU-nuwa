#!/usr/bin/env python3
"""Compile and run WifiNet's country_locale() table exactly as written in package/WifiNet.cpp

The daemon asks APPLE80211_IOC_LOCALE (28) before it will pick a channel plan, so the table is
part of the join path: an EOPNOTSUPP answer here made iOS refuse a join before it ever asked the
driver to associate. This gate pins the mapping to the fuxi port's wifi_proto_locale_from_country()
with the deliberate ROW fallback for \"XX\".
"""
import argparse
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = ROOT / 'package' / 'WifiNet.cpp'


def extract(text):
    start = text.index('uint32_t country_locale(')
    end = text.index('\n}\n', start) + 3
    return text[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cxx', default='c++')
    p.add_argument('--standard', default='c++17')
    a = p.parse_args()
    fn = extract(SRC.read_text(encoding='utf-8'))
    assert 'return 6;   // ROW' in fn, 'the ROW fallback disappeared from country_locale()'
    harness = '''#include <stdint.h>
#include <stdio.h>
''' + fn + '''
static int fails;
static void want(const char *cc, uint32_t expect) {
  const uint32_t got = country_locale(cc);
  if (got != expect) { printf("FAIL %c%c -> %u, want %u\\n", cc[0], cc[1], got, expect); fails++; }
}
int main(void) {
  want("US", 1); want("CA", 1);
  want("JP", 3); want("KR", 4);
  want("CN", 5); want("HK", 5); want("TW", 5); want("SG", 5); want("AU", 5);
  want("GB", 2); want("DE", 2); want("FR", 2); want("ES", 2); want("IT", 2); want("NL", 2);
  want("BR", 6); want("RU", 6); want("XX", 6);
  want("xx", 0); want("C1", 0); want("\\0N", 0);
  printf("country_locale cases: %s\\n", fails ? "FAIL" : "PASS");
  return fails ? 1 : 0;
}
'''
    with tempfile.TemporaryDirectory() as d:
        cpp = pathlib.Path(d) / 'loc.cpp'
        exe = pathlib.Path(d) / ('loc.exe' if sys.platform == 'win32' else 'loc')
        cpp.write_text(harness, encoding='utf-8')
        for argv in ([a.cxx, '-std=' + a.standard, '-Wall', '-Wextra', '-Werror', '-o', str(exe), str(cpp)],
                     [str(exe)]):
            r = subprocess.run(argv, capture_output=True, text=True)
            if r.returncode:
                sys.stdout.write(r.stdout + r.stderr)
                return 1
            if r.stdout:
                sys.stdout.write(r.stdout)
    return 0


if __name__ == '__main__':
    sys.exit(main())
