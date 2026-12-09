#pragma once

#include <algorithm>

namespace fc {

struct CardButtonRow {
    float firstCenterX = 0.0f;
    float centerY = 0.0f;
    float radius = 0.0f;
    float gap = 0.0f;
    float hitRadius = 0.0f;
    float progressHitTop = 0.0f;
    float contentLeft = 0.0f;
    float contentRight = 0.0f;

    float centerX(int index) const noexcept { return firstCenterX + gap * index; }
};

inline CardButtonRow compute_card_button_row(float textX, float right, float barY,
    float barHeight, float radius) noexcept {
    constexpr float kHitPadding = 9.0f;
    constexpr float kProgressHitTopPadding = 12.0f;
    constexpr float kVerticalClearance = 1.0f;
    constexpr float kHorizontalClearance = 4.0f;

    CardButtonRow row;
    row.radius = radius;
    row.hitRadius = radius + kHitPadding;
    row.contentLeft = textX;
    row.contentRight = right;
    row.progressHitTop = barY - kProgressHitTopPadding;

    const float span = (std::max)(0.0f, right - textX);
    const float availableGap = (std::max)(0.0f,
        (span - 2.0f * (row.hitRadius + kHorizontalClearance)) / 3.0f);
    const float desiredGap = (std::max)(radius * 2.9f,
        2.0f * row.hitRadius + kHorizontalClearance);
    row.gap = (std::min)(desiredGap, availableGap);
    row.firstCenterX = (textX + right - 3.0f * row.gap) * 0.5f;
    row.centerY = row.progressHitTop - row.hitRadius - kVerticalClearance;
    return row;
}

inline bool card_button_row_fits(const CardButtonRow& row) noexcept {
    constexpr float kHorizontalClearance = 4.0f;
    constexpr float kVerticalClearance = 1.0f;
    const float first = row.centerX(0);
    const float last = row.centerX(3);
    return first - row.hitRadius >= row.contentLeft + kHorizontalClearance &&
        last + row.hitRadius <= row.contentRight - kHorizontalClearance &&
        row.centerY + row.hitRadius <= row.progressHitTop - kVerticalClearance;
}

} // namespace fc
