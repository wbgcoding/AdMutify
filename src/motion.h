#pragma once

// Timing of the small motions in the settings window: pure values over time, no window and no timer.

#include <string>

// A value on its way from one number to another. Sent elsewhere while moving, it goes on from where it is.
class MotionValue {
public:
    // Jumps there at once.
    void Set(float value);
    // Travels there in ms milliseconds; 0 jumps.
    void Go(float target, unsigned long long now, unsigned ms);
    float At(unsigned long long now) const;
    float Target() const { return to_; }
    bool Moving(unsigned long long now) const { return ms_ != 0 && now - start_ < ms_; }

private:
    float from_ = 0;
    float to_ = 0;
    unsigned long long start_ = 0;
    unsigned ms_ = 0;
};

// A text that is replaced by another one. Going back to the old text half way turns the change around.
class MotionText {
public:
    void Set(const std::wstring& text);
    void Go(const std::wstring& text, unsigned long long now, unsigned ms);
    const std::wstring& Shown() const { return shown_; }
    // The text that is leaving.
    const std::wstring& Leaving() const { return leaving_; }
    // 0 = the leaving text is still in place, 1 = the shown one is.
    float At(unsigned long long now) const { return way_.At(now); }
    bool Moving(unsigned long long now) const { return way_.Moving(now); }

private:
    std::wstring shown_;
    std::wstring leaving_;
    MotionValue way_;
};
