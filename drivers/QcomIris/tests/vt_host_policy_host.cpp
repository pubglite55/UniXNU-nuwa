// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of VtHost's encoder-session request policy (kernel/VtHostPolicy.h) and the matching
// VtHost.cpp switch guards. Built by tools/check.sh: vt_host_policy_host kernel/VtHost.cpp
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include "VtHostPolicy.h"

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

    std::printf("vt_host_policy: encoder-session refusal (eset/emul/epfr/ecfr -> -12903) and decoder switch guards: ok\n");
    return 0;
}
