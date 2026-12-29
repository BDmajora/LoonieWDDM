# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     DirectDraw host regression tests
# COPYRIGHT:   Copyright 2026 LiberNT

enable_language(CXX)

host_c_test(NAME ddraw.picture_convert SOURCE t_picture_convert.cpp)
host_c_test(NAME ddraw.chain_retry SOURCE t_chain_retry.cpp)
