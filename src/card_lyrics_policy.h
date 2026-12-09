#pragma once

namespace fc {

// Pure state transition used by the card's play/pause NeoESLyric integration.
struct DesktopLyricsOwnership {
    bool cardOwned = false;

    void afterPlay(bool stateKnown, bool wasOpen, bool isOpen) noexcept {
        if (!stateKnown) return;
        const bool alreadyOwnedAndStillOpen = cardOwned && wasOpen && isOpen;
        cardOwned = isOpen && (alreadyOwnedAndStillOpen || !wasOpen);
    }

    bool beforePause() noexcept {
        const bool close = cardOwned;
        cardOwned = false;
        return close;
    }
};

} // namespace fc
