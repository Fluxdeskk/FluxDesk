# Anonymous usage statistics, see src/stats.h. Only release builds of this project pass the
# address of its relay, so other builds never report. The environment variable of the same
# name reaches packaging scripts that start fresh. The Aptabase key stays in the relay.
set(FLUX_STATS_URL "$ENV{FLUX_STATS_URL}" CACHE STRING "Address of the statistics relay. Empty builds the client without usage statistics")
if(FLUX_STATS_URL AND NOT FLUX_STATS_URL MATCHES "^https://[A-Za-z0-9.-]+/report$")
  message(FATAL_ERROR "FLUX_STATS_URL must be the relay's address, such as https://stats.example.org/report. Never put an Aptabase key here.")
endif()
set(flux_stats_url "${FLUX_STATS_URL}")
if(flux_branded)
  set(flux_stats_url "") # Someone else's product does not report to this project.
endif()
if(flux_stats_url)
  message(STATUS "Anonymous usage statistics: built in, off until someone agrees")
else()
  message(STATUS "Anonymous usage statistics: not in this build")
endif()
