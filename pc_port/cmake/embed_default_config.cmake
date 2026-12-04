# Turns IN_FILE into a comma-separated list of byte literals in OUT_FILE, for
# an #include inside an array initializer (pc_config.c's default config.cfg).
file(READ "${IN_FILE}" _hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
string(REGEX REPLACE "(0x0a,)" "\\1\n" _bytes "${_bytes}")
file(WRITE "${OUT_FILE}" "${_bytes}\n")
