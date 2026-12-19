"""Fix HTTP directory selection and listing in the pinned player."""
from hashlib import sha256

UPSTREAM_NRO_SHA = "00c598444c285d8b658fd001403141da2617d979d9a037577eabf37e43568665"
HTTP_LENGTH_OFFSET = 0x161C78
OLD_HTTP_LENGTH = bytes.fromhex("e0031caa61bb4f94")
NEW_HTTP_LENGTH = bytes.fromhex("200740f91f2003d5")
HTTP_STATUS_OFFSET = 0x161210
OLD_HTTP_STATUS = bytes.fromhex(
    "000440f9030f80522100239b227000b9c0035fd6000000000000000000000000"
)
# Load the vector's begin and end pointers, calculate the requested entry,
# and write its status only if the entry lies in [begin, end). The browser
# can still hold rows from the previous directory after replacing the list.
NEW_HTTP_STATUS = bytes.fromhex(
    "008c40a9"  # ldp x0, x3, [x0, #8]
    "040f8052"  # mov w4, #0x78
    "2100249b"  # smaddl x1, w1, w4, x0
    "3f0000eb"  # cmp x1, x0
    "222043fa"  # ccmp x1, x3, #2, hs
    "42000054"  # b.hs return
    "227000b9"  # str w2, [x1, #0x70]
    "c0035fd6"  # return: ret
)
HTTP_CONSTRUCTOR_EXIT = 0xB3A54
HTTP_CONSTRUCTOR_PADDING = 0xB3EC4
# The HTTP constructor leaves CFileBrowser::basepath initialized to "/".
# Clearing this local path makes the browser use HTTPDir for the base path,
# listing, and navigation. x28 is the CFileBrowser being constructed.
HTTP_CONSTRUCTOR_FIX = bytes.fromhex(
    "9fe300f9"  # str xzr, [x28, #0x1c0]: basepath length
    "9f230739"  # strb wzr, [x28, #0x1c8]: basepath's inline buffer
    "ebfcff17"  # b #0xb3278: resume the constructor's cleanup
)


def with_safe_http_directory(nro):
    if sha256(nro).hexdigest() != UPSTREAM_NRO_SHA:
        raise ValueError("Unexpected upstream program for HTTP compatibility fix")
    # x25 points to {char *memory; size_t size}. The callback updates size,
    # which is initialized to zero before the request, even on an empty reply.
    # Replace mov x0,x28; bl strlen with ldr x0,[x25,#8]; nop.
    patches = (
        (HTTP_LENGTH_OFFSET, OLD_HTTP_LENGTH, NEW_HTTP_LENGTH),
        (HTTP_STATUS_OFFSET, OLD_HTTP_STATUS, NEW_HTTP_STATUS),
        (HTTP_CONSTRUCTOR_EXIT, bytes.fromhex("09feff17"), bytes.fromhex("1c010014")),
        (HTTP_CONSTRUCTOR_PADDING, bytes(12), HTTP_CONSTRUCTOR_FIX),
    )
    updated = bytearray(nro)
    for offset, original, replacement in patches:
        end = offset + len(original)
        if len(replacement) != len(original) or updated[offset:end] != original:
            raise ValueError(f"Unexpected HTTP directory instructions at {offset:#x}")
        updated[offset:end] = replacement
    return bytes(updated)
