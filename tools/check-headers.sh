#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Fails when a tracked source file lacks the MPL-2.0 header.
status=0
for f in $(git ls-files -- '*.c' '*.cc' '*.cpp' '*.h' '*.hpp' '*.mm' '*.m' '*.swift' '*.kt' '*.kts' \
                            '*.cmake' 'CMakeLists.txt' '*/CMakeLists.txt' '*.sh' 'tools/git-hooks/*'); do
  case "$f" in external/*) continue ;; esac
  if ! head -n 8 "$f" | grep -q 'SPDX-License-Identifier: MPL-2.0' ||
     ! head -n 8 "$f" | grep -q 'https://mozilla.org/MPL/2.0/'; then
    echo "missing MPL-2.0 header: $f" >&2
    status=1
  fi
done
exit $status
