# SPDX-License-Identifier: EUPL-1.2
# Reads what Qt Test wrote and lists which test functions were left out, how often and why. ctest
# says nothing of them. The rows of one function count together, as some have hundreds.
export LC_ALL=C
tr -d '\r' | grep -a '^SKIP ' | sed -E 's/^SKIP *: *//; s/^([A-Za-z0-9_:]+)\([^)]*\)/\1/' |
  cut -c1-240 | sort | uniq -c
