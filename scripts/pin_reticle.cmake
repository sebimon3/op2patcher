file(SHA256 "${PAYLOAD}" PAYLOAD_SHA256)
file(CONFIGURE OUTPUT "${HEADER}" CONTENT
    "#pragma once\ninline constexpr wchar_t kExpectedFallbackPayloadHash[] = L\"@PAYLOAD_SHA256@\";\n"
    @ONLY)
