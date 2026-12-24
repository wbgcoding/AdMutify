#include "motion.h"

#include <algorithm>
#include <utility>

void MotionValue::Set(float value) {
    from_ = to_ = value;
    ms_ = 0;
}

void MotionValue::Go(float target, unsigned long long now, unsigned ms) {
    if (ms == 0) {
        Set(target);
        return;
    }
    if (target == to_) return;
    from_ = At(now);
    to_ = target;
    start_ = now;
    ms_ = ms;
}

float MotionValue::At(unsigned long long now) const {
    if (!Moving(now)) return to_;
    const float t = static_cast<float>(now - start_) / static_cast<float>(ms_);
    return from_ + (to_ - from_) * (t * t * (3 - 2 * t));
}

void MotionText::Set(const std::wstring& text) {
    shown_ = text;
    leaving_.clear();
    way_.Set(1);
}

void MotionText::Go(const std::wstring& text, unsigned long long now, unsigned ms) {
    if (ms == 0) {
        Set(text);
        return;
    }
    if (text == shown_) return;
    if (Moving(now) && text == leaving_) {
        way_.Set(1 - way_.At(now));
        std::swap(shown_, leaving_);
    } else {
        leaving_ = std::exchange(shown_, text);
        way_.Set(0);
    }
    way_.Go(1, now, ms);
}
