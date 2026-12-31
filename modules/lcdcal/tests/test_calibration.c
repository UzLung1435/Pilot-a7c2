// SPDX-License-Identifier: GPL-3.0-only
#include "../src/transform.h"
#include <assert.h>

int main(void)
{
    int p[PARAMS] = {0};
    LcdTransform identity, next;
    assert(make_transform(p, &identity));
    for (int i = 0; i < 9; ++i)
        assert(identity.mix[i] == (i % 4 ? 0 : 16384));
    for (int i = 0; i <= 1280; ++i) assert(identity.tone[i] == i);

    for (int param = 0; param < PARAMS; ++param) {
        for (int value = -8; value <= 8; ++value) {
            p[param] = value;
            int ok = make_transform(p, &next);
            assert(ok == (value >= -7 && value <= 7));
            if (!ok) continue;
            int tone = param == GAMMA || param == CONTRAST;
            assert(!!memcmp(identity.mix, next.mix, sizeof next.mix) == (!tone && value));
            assert(!!memcmp(identity.tone, next.tone, sizeof next.tone) == (tone && value));
            assert(next.tone[0] == 0 && next.tone[1280] == 1280);
            for (int i = 1; i <= 1280; ++i) assert(next.tone[i-1] <= next.tone[i]);
        }
        p[param] = 0;
    }
    p[TEMP] = 7;
    p[GAMMA] = 7;
    assert(make_transform(p, &next));
    assert((next.mix[0] + 16) / 32 == 569 && next.tone[504] == 616);
}
