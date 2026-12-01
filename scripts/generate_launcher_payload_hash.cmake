# Embed the built op2launcher.dll digest so the launcher can verify its companion DLL.
file(SHA256 "${PAYLOAD}" PAYLOAD_SHA256)
file(CONFIGURE OUTPUT "${HEADER}" CONTENT
    "#pragma once\ninline constexpr wchar_t kExpectedFallbackPayloadHash[] = L\"@PAYLOAD_SHA256@\";\n"
    @ONLY)
