cmake_minimum_required(VERSION 3.24)
file(SHA256 "${HELPER}" helper)
file(SHA256 "${SERVICE}" service)
file(CONFIGURE OUTPUT screenhash.h CONTENT "constexpr char screenHelperHash[] = \"@helper@\";
constexpr char serviceHash[] = \"@service@\";
" @ONLY)
