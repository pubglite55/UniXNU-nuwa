// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of VtHost's encoder-session request policy (kernel/VtHostPolicy.h), the matching
// VtHost.cpp switch guards, and the Dpba/Epba IOSurfaceYCbCrMatrix default (kernel/VtWire.h
// Plist serialization within the 512-byte message buffer). Built by tools/check.sh: vt_host_policy_host
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include "VtHostPolicy.h"
#include "VtWire.h"

#define CHECK(x) do { if (!(x)) { std::printf("vt_host_policy: FAILED %s:%d %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

static bool has(const std::string &text, const char *needle) {
    return text.find(needle) != std::string::npos;
}

static std::string between(const std::string &text, const char *start, const char *end) {
    const size_t a = text.find(start);
    if (a == std::string::npos) return {};
    const size_t b = text.find(end, a);
    if (b == std::string::npos) return {};
    return text.substr(a, b - a);
}

static void checkYcbcrMatrixPolicy(const std::string &source) {
    /* VtHost defaults HD 8-bit 420v IOSurfaceProperties to ITU_R_709_2; SD and 10-bit x420 stay empty. */
    const std::string helper = between(source, "constexpr uint32_t kHdYcbcrMatrixMinDimension = 960;", "// Epba:");
    CHECK(has(helper, "bool defaultHdYcbcrMatrix(const Session *s)"));
    CHECK(has(helper, "if (!s || s->tenBit) return false;"));
    CHECK(has(helper, "s->width > s->height ? s->width : s->height"));
    CHECK(has(helper, "maxDimension >= kHdYcbcrMatrixMinDimension"));
    CHECK(has(helper, "int surfaceProperties(Plist *p, const Session *s)"));
    CHECK(has(helper, "p->dict(nullptr, nullptr, 0)"));
    CHECK(has(helper, "p->string(\"IOSurfaceYCbCrMatrix\")"));
    CHECK(has(helper, "p->string(\"ITU_R_709_2\")"));
    CHECK(has(helper, "return p->dict(keys, values, 1);"));

    const std::string dpba = between(source, "void pixelBufferAttributes(Session *s) {", "// What the decoder is not given");
    CHECK(has(dpba, "p->string(\"IOSurfaceProperties\")"));
    CHECK(has(dpba, "surfaceProperties(p, s)"));
    CHECK(!has(dpba, "p->dict(nullptr, nullptr, 0)"));
    CHECK(!has(dpba, "YCbCrMatrix"));

    const std::string epba = between(source, "void encoderPixelBufferAttributes(Session *s) {", "// esta: the encoder");
    CHECK(has(epba, "p->string(\"IOSurfaceProperties\")"));
    CHECK(has(epba, "surfaceProperties(p, s)"));
    CHECK(!has(epba, "p->dict(nullptr, nullptr, 0)"));
    CHECK(!has(epba, "YCbCrMatrix"));
}

static void checkCopyFrameCacheSync(const std::string &source) {
    /* The copy path writes decoded luma/chroma through the CPU cache into the guest's pool surface: flush the lines
       after unmapping and before complete() so non-coherent readers (GPU/display) see the copied frame. */
    const std::string copy = between(source, "void copyFrame(Session *s, const Mapped &from, const SurfaceView &to) {",
                                     "\nvoid handOverDropped");
    CHECK(!copy.empty());
    const size_t released = copy.find("OSSafeReleaseNULL(map);");
    const size_t flushed = copy.find("memory->performOperation(kIOMemoryIncoherentIOFlush, 0, to.size);");
    const size_t completed = copy.find("memory->complete();");
    CHECK(released != std::string::npos && flushed != std::string::npos && completed != std::string::npos);
    CHECK(released < flushed && flushed < completed);

    /* emitFrame still drops the CPU's stale lines over the VPU's OUTPUT buffer before copyFrame reads it. */
    const std::string emit = between(source, "bool emitFrame(Session *s, unsigned index, int64_t frame, uint32_t bytesused) {",
                                     "\nvoid forgetFrame");
    CHECK(!emit.empty());
    const size_t vpuFlush = emit.find("if (buffer.buffer) buffer.buffer->performOperation(kIOMemoryIncoherentIOFlush, 0, bytesused);");
    const size_t copyCall = emit.find("copyFrame(s, buffer, surface);");
    CHECK(vpuFlush != std::string::npos && copyCall != std::string::npos && vpuFlush < copyCall);
}

static void checkPlistFits() {
    /* The Dpba plist with the HD BT.709 IOSurfaceProperties fits the 512-byte buffer and carries its strings. */
    using namespace vtwire;
    Plist p;
    const int format = p.integer(875704438);
    const int propKeys[1] = {p.string("IOSurfaceYCbCrMatrix")};
    const int propValues[1] = {p.string("ITU_R_709_2")};
    const int props = p.dict(propKeys, propValues, 1);
    const int keys[7] = {p.string("Width"), p.string("Height"), p.string("PixelFormatType"), p.string("BytesPerRowAlignment"),
                         p.string("PlaneAlignment"), p.string("IOSurfaceProperties"), p.string("ExtendedPixelsBottom")};
    const int values[7] = {p.integer(1920), p.integer(1080), p.array(&format, 1), p.integer(128), p.integer(256), props, p.integer(8)};
    const int attributes = p.dict(keys, values, 7);
    CHECK(p.ok());
    uint8_t buffer[512] = {};
    const uint8_t uuid[16] = {};
    Writer w(buffer, sizeof buffer);
    w.header(cc("Dpba"), 0, uuid, 0);
    w.plist(cc(",pba"), p, attributes);
    CHECK(w.ok());
    const uint32_t size = w.size();
    CHECK(size > 0 && size <= sizeof buffer);
    Param a;
    CHECK(param(buffer, size, cc(",pba"), a));
    CHECK(a.type == cc("=pls") && a.size > 0);
    const std::string plist(reinterpret_cast<const char *>(a.value), a.size);
    CHECK(has(plist, "bplist00"));
    CHECK(has(plist, "IOSurfaceProperties"));
    CHECK(has(plist, "IOSurfaceYCbCrMatrix"));
    CHECK(has(plist, "ITU_R_709_2"));

    /* 10-bit x420 / SD keep IOSurfaceProperties empty and still fit. */
    Plist q;
    const int qformat = q.integer(int64_t(cc("x420")));
    const int qkeys[6] = {q.string("Width"), q.string("Height"), q.string("PixelFormatType"), q.string("BytesPerRowAlignment"),
                          q.string("PlaneAlignment"), q.string("IOSurfaceProperties")};
    const int qvalues[6] = {q.integer(1920), q.integer(1080), q.array(&qformat, 1), q.integer(64), q.integer(256),
                            q.dict(nullptr, nullptr, 0)};
    const int qattributes = q.dict(qkeys, qvalues, 6);
    CHECK(q.ok());
    Writer qw(buffer, sizeof buffer);
    qw.header(cc("Dpba"), 0, uuid, 0);
    qw.plist(cc(",pba"), q, qattributes);
    CHECK(qw.ok() && qw.size() > 0 && qw.size() <= sizeof buffer);
}

int main(int argc, char **argv) {
    /* Encoder-session requests succeed only with the paravirtualized encoder and its +enc session. */
    CHECK(vthost::InvalidSession == -12903);
    CHECK(vthost::encoderSessionReply(false, false) == -12903);
    CHECK(vthost::encoderSessionReply(false, true) == -12903);
    CHECK(vthost::encoderSessionReply(true, false) == -12903);
    CHECK(vthost::encoderSessionReply(true, true) == 0);

    CHECK(argc == 2);
    std::ifstream input(argv[1], std::ios::binary);
    CHECK(input.good());
    const std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    CHECK(has(source, "#include \"VtHostPolicy.h\""));

    /* eset/emul/epfr answer -12903 when VtEncoder=false or the encoder session is missing. */
    const std::string props = between(source, "case cc(\"eset\"): case cc(\"emul\"): case cc(\"epfr\"):",
                                      "case cc(\"esta\"):");
    CHECK(has(props, "vthost::encoderSessionReply(VtEncoder, s != nullptr)"));
    CHECK(!has(props, "replyStatus(c, h, 0)"));

    /* ecfr answers -12903 for !VtEncoder / missing session before touching a session worker. */
    const std::string complete = between(source, "case cc(\"ecfr\"):", "case cc(\"einv\"):");
    CHECK(has(complete, "if (!VtEncoder || !s)"));
    CHECK(has(complete, "replyStatus(c, h, vthost::InvalidSession);"));
    CHECK(has(complete, "if (s->workerRunning) {"));
    CHECK(complete.find("if (!VtEncoder || !s)") < complete.find("if (s->workerRunning) {"));

    /* Decoder message cases stay intact. */
    CHECK(has(source, "case cc(\"+dec\"): createDecoder(c, h, m, n); break;"));
    CHECK(has(source, "case cc(\"dset\"): replyStatus(c, h, 0); break;"));
    CHECK(has(source, "case cc(\"dmul\"): replyStatus(c, h, 0); break;"));
    CHECK(has(source, "case cc(\"dsta\"): {"));
    CHECK(has(source, "case cc(\"dsup\"): case cc(\"esup\"):\n        supportedProperties(c, h);"));
    CHECK(has(source, "case cc(\"dcop\"): case cc(\"ecop\"): {"));
    CHECK(has(source, "case cc(\"dfrm\"): {"));
    const std::string decoder = between(source, "case cc(\"+dec\"):", "case cc(\"dset\"):");
    CHECK(!has(decoder, "encoderSessionReply") && !has(decoder, "InvalidSession"));
    const std::string dsup = between(source, "case cc(\"dsup\"): case cc(\"esup\"):", "case cc(\"ecop\"):");
    CHECK(!has(dsup, "encoderSessionReply") && !has(dsup, "InvalidSession"));

    checkYcbcrMatrixPolicy(source);
    checkCopyFrameCacheSync(source);
    checkPlistFits();

    std::printf("vt_host_policy: encoder-session refusal (eset/emul/epfr/ecfr -> -12903), decoder switch guards, HD 420v IOSurfaceYCbCrMatrix default, copyFrame cache flush and 512-byte Plist fit: ok\n");
    return 0;
}
