#include "ltc.h"

#include <ltc_tables.h>

namespace giant::render {

static_assert(sizeof(k_ltc_mat_1) == sizeof(double) * k_ltc_size * k_ltc_size * 4);
static_assert(sizeof(k_ltc_mat_2) == sizeof(double) * k_ltc_size * k_ltc_size * 4);

std::vector<float> make_ltc_table() {
    std::vector<float> out(usize{k_ltc_size} * k_ltc_size * 8);
    for (usize i = 0; i < usize{k_ltc_size} * k_ltc_size; ++i) {
        for (usize c = 0; c < 4; ++c) {
            out[i * 8 + c] = static_cast<float>(k_ltc_mat_1[i * 4 + c]);
            out[i * 8 + 4 + c] = static_cast<float>(k_ltc_mat_2[i * 4 + c]);
        }
    }
    return out;
}

} // namespace giant::render
