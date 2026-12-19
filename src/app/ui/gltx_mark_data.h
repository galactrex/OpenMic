#pragma once
// The Galactrex mark, the exact vector of design/concepts/shared/gltx-mark.svg (itself the path of
// GLTX PREMIUM public/assets/app-icons/gltxhub.svg): closed polygons filled even-odd, in the SVG's
// user units. viewBox "30 74 940 914". Regenerate from that SVG; never redraw it by hand.
#include <array>

namespace om::ui::gltx {

struct Pt { float x, y; };
inline constexpr float kViewX = 30.f, kViewY = 74.f, kViewW = 940.f, kViewH = 914.f;

inline constexpr std::array<Pt, 56> kFigure0{{
    {37.f, 80.5f}, {963.f, 80.2f}, {963.f, 981.9f}, {817.5f, 836.f}, {792.f, 807.f}, {788.f, 806.f}, {767.f, 784.6f},
    {747.7f, 762.f}, {736.f, 753.f}, {696.f, 709.5f}, {616.f, 792.5f}, {551.3f, 794.f}, {558.4f, 805.f},
    {563.2f, 807.f}, {599.f, 848.1f}, {600.f, 852.2f}, {502.f, 851.7f}, {477.2f, 821.f}, {451.8f, 795.f},
    {432.3f, 769.f}, {402.9f, 739.f}, {388.2f, 719.f}, {404.f, 712.4f}, {411.f, 705.5f}, {477.6f, 625.f},
    {468.f, 615.4f}, {401.3f, 615.f}, {423.f, 551.7f}, {517.f, 551.6f}, {565.1f, 604.f}, {550.5f, 628.f},
    {481.5f, 714.f}, {503.6f, 743.f}, {543.f, 784.5f}, {654.7f, 667.f}, {570.f, 576.7f}, {550.1f, 552.f},
    {627.f, 551.7f}, {654.8f, 579.f}, {655.7f, 583.f}, {676.9f, 605.f}, {697.f, 622.8f}, {765.1f, 552.f},
    {846.f, 551.6f}, {845.f, 556.f}, {783.7f, 617.f}, {738.5f, 667.f}, {870.f, 802.6f}, {905.6f, 836.f},
    {905.6f, 139.f}, {904.f, 137.7f}, {94.f, 138.3f}, {93.9f, 861.f}, {470.f, 861.4f}, {522.5f, 916.f},
    {37.f, 916.1f},
}};
inline constexpr std::array<Pt, 23> kFigure1{{
    {251.f, 203.8f}, {486.2f, 204.f}, {485.7f, 272.f}, {278.f, 272.4f}, {219.9f, 351.f}, {220.f, 365.3f},
    {278.f, 435.5f}, {415.f, 435.5f}, {416.f, 388.6f}, {306.9f, 388.f}, {306.7f, 319.f}, {486.f, 318.5f},
    {486.4f, 452.f}, {451.4f, 493.f}, {444.f, 505.1f}, {247.f, 504.4f}, {230.7f, 490.f}, {151.f, 391.7f},
    {146.8f, 372.f}, {146.6f, 350.f}, {154.f, 322.1f}, {235.7f, 212.f}, {244.f, 204.6f},
}};
inline constexpr std::array<Pt, 8> kFigure2{{
    {531.f, 203.8f}, {600.5f, 204.f}, {601.f, 435.6f}, {846.f, 435.6f}, {841.3f, 445.f}, {817.7f, 472.f},
    {796.f, 504.1f}, {530.7f, 505.f},
}};
inline constexpr std::array<Pt, 11> kFigure3{{
    {178.f, 551.8f}, {397.f, 552.f}, {386.6f, 572.f}, {370.f, 614.9f}, {306.6f, 616.f}, {306.f, 792.9f},
    {243.8f, 793.f}, {243.5f, 616.f}, {153.6f, 615.f}, {153.7f, 571.f}, {165.f, 556.7f},
}};

}  // namespace om::ui::gltx
