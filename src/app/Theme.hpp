#pragma once

#include "smoothview/core/Types.hpp"

namespace sv::theme {

// Window and flat surfaces
inline constexpr Color bg = Color::fromHex(0x070A11);
inline constexpr Color bgTop = Color::fromHex(0x090D16);
inline constexpr Color topBar = Color::fromHex(0x090D16);
inline constexpr Color sidebar = Color::fromHex(0x0A0F19);
inline constexpr Color panel = Color::fromHex(0x0C131E);
inline constexpr Color panelTop = Color::fromHex(0x0C131E);
inline constexpr Color panelBottom = Color::fromHex(0x0A1019);
inline constexpr Color panelRaised = Color::fromHex(0x0E1725);
inline constexpr Color rowHover = Color::fromHex(0x0D1522);
inline constexpr Color rowSelectedTop = Color::fromHex(0x101D30);
inline constexpr Color rowSelectedBottom = Color::fromHex(0x0C1727);
inline constexpr Color border = Color::fromHex(0x1A2536);
inline constexpr Color borderSoft = Color::fromHex(0x131C2A);
inline constexpr Color borderStrong = Color::fromHex(0x2B3D56);

// Typography
inline constexpr Color text = Color::fromHex(0xEAF1FB);
inline constexpr Color textSecondary = Color::fromHex(0xA8B6CB);
inline constexpr Color textMuted = Color::fromHex(0x75859C);
inline constexpr Color textFaint = Color::fromHex(0x506178);

// Accents
inline constexpr Color accent = Color::fromHex(0x4DD9FF);
inline constexpr Color accentStrong = Color::fromHex(0x1EC5F2);
inline constexpr Color accentInk = Color::fromHex(0x04131C);
inline constexpr Color positive = Color::fromHex(0x52E6A3);
inline constexpr Color warning = Color::fromHex(0xFFB454);
inline constexpr Color danger = Color::fromHex(0xFF6B7A);

// Plot
inline constexpr Color plotTop = Color::fromHex(0x0B121E);
inline constexpr Color plotBottom = Color::fromHex(0x080D15);
inline constexpr Color plotBorder = Color::fromHex(0x1B283A);
inline constexpr Color gridMajor = Color(255, 255, 255, 17);
inline constexpr Color gridMinor = Color(255, 255, 255, 7);
inline constexpr Color gridZero = Color(255, 255, 255, 32);
inline constexpr Color overviewTop = Color::fromHex(0x0B121D);
inline constexpr Color overviewBottom = Color::fromHex(0x080D15);

// Buttons
inline constexpr Color button = Color::fromHex(0x0D1522);
inline constexpr Color buttonHover = Color::fromHex(0x132034);
inline constexpr Color buttonPressed = Color::fromHex(0x0B121E);
inline constexpr Color buttonBorder = Color::fromHex(0x1F2D42);

} // namespace sv::theme
