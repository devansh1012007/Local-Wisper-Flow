#include "os/LinuxPlatform.h"

#include <doctest/doctest.h>

TEST_CASE("proc exe basename normalization accepts deleted executable after upgrade") {
    using lwf::linuxplatform::NormalizeProcExeBasename;

    CHECK(NormalizeProcExeBasename("/usr/bin/local-wisper-flow") == "local-wisper-flow");
    CHECK(NormalizeProcExeBasename("/usr/bin/local-wisper-flow (deleted)") ==
          "local-wisper-flow");
    CHECK(NormalizeProcExeBasename("local-wisper-flow (deleted)") == "local-wisper-flow");
}

TEST_CASE("proc exe normalization strips only the exact trailing deleted marker") {
    using lwf::linuxplatform::NormalizeProcExeBasename;

    CHECK(NormalizeProcExeBasename("/opt/local-wisper-flow (deleted) copy") ==
          "local-wisper-flow (deleted) copy");
    CHECK(NormalizeProcExeBasename("/usr/bin/other-daemon (deleted)") ==
          "other-daemon");
    CHECK(NormalizeProcExeBasename("/usr/bin/local-wisper-flow") != "other-daemon");
    CHECK(NormalizeProcExeBasename("") == "");
}
