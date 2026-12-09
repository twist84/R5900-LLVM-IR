#pragma once

namespace ee
{
    // Semantic identity, independent of compiler version or optimisation.
    // Change the approximate token when its arithmetic contract changes.
    inline constexpr char k_fmac_arithmetic_policy[] =
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        "full-significand-native-root-conversion-add-mac-v5";
#else
        "strict-booth-v1";
#endif
}
