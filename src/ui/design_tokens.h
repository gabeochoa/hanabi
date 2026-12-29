#pragma once

// ---------------------------------------------------------------------------
// The reference's numbers, in one place.
//
// Everything here is points at 100% interface size. Colours aren't here --
// they're rules, in color_math.h, and a hex is only one theme's answer to one
// of them. What is here is the geometry a surface needs before it can draw
// itself correctly: the spacing scale, the radii, the borders and shadows,
// how tall a control is, and the shell's own measurements for the cards, tabs,
// splits and dock that a later lane builds.
//
// Two kinds of number live side by side and they're labelled, because
// confusing them is how a plausible value becomes a citation. Most of this
// the reference states in its own source. A few it doesn't contain at all --
// a grouped form's insets, traffic-light diameter, several line heights --
// and those are hanabi's explicit choices, marked as such where they appear.
//
// The retro and toy themes aren't here. Their geometry is a layout system of
// its own rather than a second column in this table.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

namespace theme {

// The opacities every translucent token is drawn at. Keep them as opacities:
// an alpha byte can't hold 6%, and the composite is where that shows.
namespace opacity {
inline constexpr double kSelected = 0.25;
inline constexpr double kStatusTint = 0.16;
inline constexpr double kSeparator = 0.20;
inline constexpr double kTertiaryStart = 0.75;
inline constexpr double kQueuedCard = 0.12;
inline constexpr double kQueuedBubble = 0.30;
inline constexpr double kScrimDark = 0.35;
inline constexpr double kScrimLight = 0.20;
// One wash: text at 9% under the pointer and 22% under a press, rows and
// buttons and dark and light alike. The two names stay because call sites
// say which they mean, not because the numbers differ.
inline constexpr double kRowHover = 0.09;
inline constexpr double kButtonHoverDarkPane = 0.09;
inline constexpr double kButtonHoverLightPane = 0.09;
inline constexpr double kPressMultiple = 0.22 / 0.09;
inline constexpr double kPressedUnfilledContent = 0.70;
inline constexpr double kDisabledUnfilledContent = 0.40;
inline constexpr double kFilledHoverWhite = 0.10;
inline constexpr double kFilledPressBlack = 0.22;
inline constexpr double kDisabledFilledFill = 0.35;
inline constexpr double kDisabledFilledLabel = 0.55;
inline constexpr double kChipFill = 0.16;
inline constexpr double kCatalogChipOffBorder = 0.35;
inline constexpr double kTintedPillOn = 0.16;
inline constexpr double kTintedPillOff = 0.08;
inline constexpr double kTintedPillBorderMultiple = 2.5;
inline constexpr double kToggleChipOffBorder = 0.55;
inline constexpr double kBanner = 0.12;
inline constexpr double kElementContainerTone = 0.22;
inline constexpr double kElementMutedWash = 0.06;
inline constexpr double kElementToneEdge = 0.50;
inline constexpr double kSegmentSelected = 0.35;
inline constexpr double kSegmentBorder = 0.70;
// The field well is text at 6% (kSearchFieldGround); black at 22% is the
// segment track's own token now, because a track isn't a field.
inline constexpr double kSegmentTrackBlack = 0.22;
inline constexpr double kFieldBorder = 0.30;
inline constexpr double kSearchFieldGround = 0.06;
inline constexpr double kRoundIconDisabledCircle = 0.28;
inline constexpr double kRoundIconDisabledGlyph = 0.45;
inline constexpr double kBackdropVeilBed = 0.30;
// Inactive tabs keep their alpha, so the backdrop shows through them.
// Flattening one to a hex loses the effect the alpha exists for.
inline constexpr double kInactiveTab = 0.78;
inline constexpr double kInactiveTabHover = 0.90;
inline constexpr double kGrabBar = 0.22;
inline constexpr double kGrabBarDragging = 0.40;
inline constexpr double kMiniBorder = 0.20;
inline constexpr double kTabBorder = 0.08;
inline constexpr double kSelectedTabTopHairline = 0.14;
inline constexpr double kComposerDockFocusWash = 0.02;
inline constexpr double kTranscriptRowCard = 0.60;
inline constexpr double kQuoteRule = 0.55;
inline constexpr double kBlockRule = 0.30;
// System-colour fills in the mini window. The opacities are the reference's;
// the colours follow the system appearance rather than the theme, so this
// file deliberately doesn't name a hex for them.
inline constexpr double kMiniStripFill = 0.55;
inline constexpr double kMiniMenuChip = 0.50;
inline constexpr double kMiniEmptyCell = 0.45;
inline constexpr double kMiniEmptyCellBorder = 0.35;
}  // namespace opacity

namespace space {
// These don't scale with interface size on their own. A call site that should
// scale puts one through chrome_scale() below, and plenty don't.
inline constexpr float kXxs = 2.0f;
inline constexpr float kXs = 4.0f;
inline constexpr float kS = 8.0f;
inline constexpr float kM = 12.0f;
inline constexpr float kL = 16.0f;
inline constexpr float kXl = 24.0f;
inline constexpr float kXxl = 32.0f;

// Element cards carry a second, smaller scale, because their gap words come
// from the wire.
namespace element {
inline constexpr float kHairline = 2.0f;
inline constexpr float kTight = 4.0f;
inline constexpr float kRegular = 8.0f;
inline constexpr float kLoose = 12.0f;
inline constexpr float kWide = 20.0f;
inline constexpr float kColumn = 16.0f;
inline constexpr float kStackGapNone = 0.0f;
inline constexpr float kStackGapSmall = 4.0f;
inline constexpr float kStackGapDefault = 12.0f;
inline constexpr float kStackGapLarge = 20.0f;
}  // namespace element
}  // namespace space

namespace radius {
inline constexpr float kInner = 4.0f;  // the floor for concentric radii
inline constexpr float kElement = 6.0f;
inline constexpr float kControl = 8.0f;
// The token says 12 and the card chrome draws 10, and most cards in the app
// use the chrome. Both numbers are real, so both are named.
inline constexpr float kCard = 12.0f;
inline constexpr float kCardChrome = 12.0f;
inline constexpr float kPanel = 18.0f;
inline constexpr float kComposerCapsule = 26.0f;  // glass only
inline constexpr float kComposerCard = 30.0f;     // Card and the animated style
inline constexpr float kWindowFrame = 13.0f;      // continuous, sidebar card too
inline constexpr float kTile = 9.0f;              // continuous
inline constexpr float kMini = 9.0f;              // continuous
inline constexpr float kPaneFocus = 13.0f;        // continuous
// The tab shape is drawn by hand with quadratic corners, so a continuous
// rounded rectangle at this radius will look close and measure differently.
// The soft-tab lane owns that shape; this is only its radius.
inline constexpr float kTab = 10.0f;
inline constexpr float kTabMini = 8.0f;
inline constexpr float kPopover = 12.0f;
inline constexpr float kClickableRow = 6.0f;
inline constexpr float kSidebarRow = 6.0f;
inline constexpr float kSearchField = 6.0f;
inline constexpr float kCatalogRow = 6.0f;
inline constexpr float kKeycap = 4.0f;
inline constexpr float kField = 6.0f;
inline constexpr float kDesignButton = 6.0f;
inline constexpr float kCatalogButton = 6.0f;
inline constexpr float kSegmentTrack = 6.0f;
inline constexpr float kBanner = 8.0f;
inline constexpr float kHeaderWash = 6.0f;
inline constexpr float kBubble = 10.0f;
inline constexpr float kTranscriptRowCard = 6.0f;
inline constexpr float kNewChatCard = 10.0f;
inline constexpr float kNewChatWell = 6.0f;
inline constexpr float kGridPickerCell = 6.0f;
inline constexpr float kEmptyMiniCell = 10.0f;

inline float concentric(float outer, float inset) {
    return std::max(outer - inset, kInner);
}
}  // namespace radius

namespace stroke {
// 1pt almost everywhere: cards, chips, fields, the mini window, tab
// silhouettes, keycaps, popovers.
inline constexpr float kHairline = 1.0f;
inline constexpr float kQuoteRule = 2.0f;
inline constexpr float kSidebarFocusedPaneRing = 1.5f;
// Focus rings come in three sizes, and which one you get depends on which
// control family you're in.
inline constexpr float kFocusDesignButtonWidth = 3.0f;
inline constexpr float kFocusDesignButtonGap = 2.0f;
inline constexpr float kFocusCatalogWidth = 2.0f;
inline constexpr float kFocusCatalogGap = 2.0f;
inline constexpr float kFocusCatalogRowInset = 1.0f;
inline constexpr float kEmptyCellDashOn = 5.0f;
inline constexpr float kEmptyCellDashOff = 4.0f;

// The pane outline, at a strength from 0.5 to 1.5. Pane ring, composer ring
// and sidebar highlight all default on.
inline constexpr double kPaneFocusStrengthDefault = 1.0;
inline float pane_focus_width(double strength = kPaneFocusStrengthDefault) {
    return static_cast<float>(2.0 * std::clamp(strength, 0.5, 1.5));
}
inline double pane_focus_opacity(double strength = kPaneFocusStrengthDefault) {
    return std::min(1.0, 0.4 + 0.6 * std::clamp(strength, 0.5, 1.5));
}
}  // namespace stroke

struct ShadowToken {
    double alpha = 0.0;  // black, at this opacity
    float radius = 0.0f; // a blur radius, not a spread
    float y = 0.0f;      // positive downward
};

namespace shadow {
// A lane porting these into hanabi's renderer should expect to tune the blur
// once against a capture: the reference's radius is a Gaussian blur and
// afterhours stacks a handful of layered rectangles.
inline constexpr ShadowToken kWindowCard{0.32, 11.0f, 4.0f};
inline constexpr ShadowToken kMiniWindow{0.45, 11.0f, 5.0f};
inline constexpr ShadowToken kPopover{0.25, 10.0f, 3.0f};
// Dark themes get an edge instead of a shadow under the composer card.
inline constexpr ShadowToken kComposerCardDark{0.0, 8.0f, 4.0f};
inline constexpr ShadowToken kComposerCardLight{0.05, 8.0f, 4.0f};
inline constexpr ShadowToken kLandingGlassDark{0.04, 7.5f, 8.0f};
inline constexpr ShadowToken kLandingGlassLight{0.02, 7.5f, 8.0f};
inline constexpr float kLandingGlassRimWidth = 0.5f;
inline constexpr double kLandingGlassRimDark = 0.45;
inline constexpr double kLandingGlassRimLight = 0.09;
inline constexpr ShadowToken kHoverPlateRest{0.10, 28.0f, 10.0f};
inline constexpr ShadowToken kHoverPlateHovered{0.24, 70.0f, 30.0f};
inline constexpr float kHoverPlateHoveredScale = 0.94f;
}  // namespace shadow

// ---------------------------------------------------------------------------
// Type
// ---------------------------------------------------------------------------
//
// Four chrome steps and two weights, plus the exceptions, which are real and
// shouldn't be tidied into the ramp: the composer strip keeps 11pt labels
// because its measured fit ladder was tuned against them, toggle chips in
// that same strip use 10, and transcript prose isn't chrome at all.
namespace type_scale {
inline constexpr float kCaption = 10.0f;
inline constexpr float kBody = 12.0f;
inline constexpr float kTitle = 16.0f;
inline constexpr float kLargeTitle = 20.0f;

// Every older role name maps onto one of the four: micro, nano and caption are
// the same font, and bodyMedium is semibold despite its name.
inline constexpr float kMicro = kCaption;
inline constexpr float kNano = kCaption;
inline constexpr float kInput = kBody;
inline constexpr float kCode = kBody;
inline constexpr float kSubheading = kTitle;  // regular; heading is semibold
inline constexpr float kDisplay = kLargeTitle;

inline constexpr float kStripLabel = 11.0f;
inline constexpr float kStripGlyph = 9.0f;
inline constexpr float kDesignButtonLabel = 11.0f;  // medium, one line
inline constexpr float kToggleChipLabel = 11.0f;
inline constexpr float kToggleChipGlyph = 9.0f;
inline constexpr float kMiniTabTitle = 11.5f;
inline constexpr float kKeycap = 12.0f;  // monospaced
inline constexpr float kGlyphSmall = 8.0f;
inline constexpr float kGlyphLarge = 18.0f;

namespace transcript {
inline constexpr float kBody = 13.0f;
inline constexpr std::array<float, 4> kHeading{20.0f, 17.0f, 15.0f, 13.0f};
inline constexpr std::array<float, 4> kHeadingSpaceAbove{4.0f, 3.0f, 2.0f, 0.0f};
inline constexpr float kTableHeader = 12.0f;
inline constexpr float kTableBody = 13.0f;
inline constexpr float kCodeBlock = 12.0f;  // inline code takes the prose size
inline constexpr float kTimestamp = 10.0f;
inline constexpr float kFoldLabel = 10.0f;
inline constexpr float kFoldChevron = 9.0f;
inline constexpr float kParagraphSpacing = 6.0f;
inline constexpr float kBulletSpacing = 2.0f;
inline constexpr float kBulletNestStep = 14.0f;
inline constexpr float kQuoteIndent = 14.0f;
inline constexpr float kBlockRuleSpace = 4.0f;
inline constexpr int kTableRowCap = 50;
}  // namespace transcript

// Per-side typeface and line spacing. Sizes store points, and the scale a lane
// needs is clamped(points) / 13; code doesn't take that scale.
inline constexpr float kSideDefaultPoints = 13.0f;
inline constexpr float kSideMinPoints = 10.0f;
inline constexpr float kSideMaxPoints = 24.0f;
inline constexpr int kLineSpacingDefaultPercent = 100;
inline constexpr int kLineSpacingMinPercent = 100;
inline constexpr int kLineSpacingMaxPercent = 200;
inline constexpr int kLineSpacingStepPercent = 5;

// Code's reference size of 13 is a ratio, not a drawn size. Every code request
// scales by resolved / 13 and rounds, so a 12pt block at the default draws at
// 12 and picking 16 in Settings draws that same block at 15.
inline constexpr float kCodeReferenceSize = 13.0f;
inline constexpr float kCodeExplicitMin = 10.0f;
inline constexpr float kCodeExplicitMax = 20.0f;
inline float code_size(float requested, float resolved) {
    return std::round(requested * resolved / kCodeReferenceSize);
}

// The reference doesn't tokenise line height: chrome text takes whatever the
// face gives it, and prose adds spacing between lines only above 100%. These
// are measurements on one Mac with one version of the chrome face, kept here
// because a custom text stack needs something to aim at. A lane that bakes in
// a multiplier instead will drift on every face but one, and chrome text may
// still land a point off — the transcript maths calls the same platform API
// these were read from, and the chrome layout may not.
enum class MeasuredFace { Chrome, System };
inline std::optional<float> measured_line_height(MeasuredFace face, float pt) {
    struct Row {
        float pt;
        float chrome;
        float system;
    };
    constexpr std::array<Row, 8> table{{
        {10.0f, 13.0f, 12.0f}, {11.0f, 14.0f, 13.0f}, {12.0f, 15.0f, 15.0f},
        {13.0f, 16.0f, 16.0f}, {15.0f, 19.0f, 18.0f}, {16.0f, 20.0f, 18.0f},
        {17.0f, 22.0f, 20.0f}, {20.0f, 25.0f, 23.0f},
    }};
    for (const Row row : table)
        if (row.pt == pt)
            return face == MeasuredFace::Chrome ? row.chrome : row.system;
    return std::nullopt;
}
// Ascender minus descender plus leading, as a share of the point size.
// Leading is zero for both faces.
inline constexpr double kChromeFaceMetricRatio = 1.2885;
inline constexpr double kSystemFaceMetricRatio = 1.1777;
}  // namespace type_scale

// Window zoom is one stored value; interface size is the nearest chrome step
// to it. Prose keeps zooming past both ends while chrome doesn't, which is why
// a 200% window has huge messages in a 150% sidebar. Interface size in
// Settings only moves the zoom when the picked step differs from the step the
// current zoom already maps to, so picking 100% over 90% prose does nothing,
// on purpose. The model is here; scaling every pinned chrome metric is the
// zoom lane's work, and it isn't done by defining this.
namespace zoom {
inline constexpr std::array<int, 9> kWindowStopsPercent{
    70, 80, 90, 100, 110, 125, 150, 175, 200};
inline constexpr std::array<int, 4> kInterfaceStepsPercent{100, 110, 125, 150};

inline int interface_step(int window_zoom_percent) {
    const int held = std::clamp(window_zoom_percent, 100, 150);
    int best = kInterfaceStepsPercent.front();
    for (const int step : kInterfaceStepsPercent)
        if (std::abs(step - held) < std::abs(best - held)) best = step;
    return best;
}

// Chrome metrics scale and then round to whole points.
inline float chrome_metric(float pt, int interface_percent) {
    return std::round(pt * static_cast<float>(interface_percent) / 100.0f);
}
}  // namespace zoom

// ---------------------------------------------------------------------------
// Controls
// ---------------------------------------------------------------------------
namespace control_tokens {
// The hit floor is 24, while 28 stays the comfortable figure. Controls
// already at 28, like the bubble verbs, don't shrink to meet the floor.
// There's a third number underneath both, and it's what a plain clickable
// surface grows to.
inline constexpr float kHitFloor = 24.0f;
inline constexpr float kHitComfortable = 28.0f;
inline constexpr float kClickTargetHeight = 16.0f;

struct Box {
    float height = 0.0f;
    float pad_x = 0.0f;
    float pad_y = 0.0f;
    float radius = 0.0f;
};

// The three design buttons. Primary and destructive are filled; secondary is
// a ghost that washes under the pointer, with no fill or border at rest. A
// small action still takes clicks over 24.
inline constexpr Box kDesignAction{24.0f, 12.0f, 4.0f, radius::kDesignButton};
inline constexpr Box kDesignActionSmall{20.0f, 8.0f, 2.0f, radius::kDesignButton};
inline constexpr float kDesignActionGlyphGap = 4.0f;
inline constexpr float kDesignIconPlate = 24.0f;
inline constexpr Box kDesignChip{24.0f, 8.0f, 4.0f, 12.0f};  // capsule

// The catalog controls that remain. Chrome migrated to the three above first
// and the rest of the app hasn't followed, so migrating everything in one
// lane would go further than the reference did.
inline constexpr Box kCatalogPlain{24.0f, 8.0f, 4.0f, radius::kCatalogButton};
inline constexpr Box kCatalogPrimary{24.0f, 10.0f, 4.0f, radius::kCatalogButton};
inline constexpr float kCatalogPrimaryOuterMargin = 6.0f;
inline constexpr float kCatalogSpinnerGap = 4.0f;
inline constexpr Box kCatalogChip{24.0f, 8.0f, 3.0f, 12.0f};  // capsule
inline constexpr Box kCatalogRow{26.0f, 8.0f, 4.0f, radius::kCatalogRow};
inline constexpr float kCatalogRowCompact = 16.0f;
inline constexpr Box kField{24.0f, 8.0f, 4.0f, radius::kField};
inline constexpr Box kSegment{22.0f, 8.0f, 2.0f, radius::kSegmentTrack};
inline constexpr float kSegmentInset = 2.0f;
inline constexpr float kSegmentCompactInset = 1.0f;
inline constexpr float kSegmentCompactPadX = 6.0f;
inline constexpr Box kBanner{0.0f, 8.0f, 5.0f, radius::kBanner};
inline constexpr float kBannerCompactPadY = 4.0f;
inline constexpr Box kPill{0.0f, 8.0f, 3.0f, 0.0f};  // capsule, 1pt border
inline constexpr Box kPillSmall{0.0f, 6.0f, 2.0f, 0.0f};
inline constexpr Box kToggleChip{24.0f, 6.0f, 2.0f, 12.0f};
inline constexpr float kToggleChipGap = 3.0f;
inline constexpr Box kKeycap{0.0f, 5.0f, 2.0f, radius::kKeycap};
inline constexpr float kKeycapGap = 3.0f;

// Popovers fill with the canvas rather than the surface, and cap their height
// on a whole row rather than mid-row. Widths and the anchor gap scale with
// interface size.
inline constexpr std::array<float, 3> kPopoverWidths{260.0f, 320.0f, 440.0f};
inline constexpr float kPopoverAnchorGap = 6.0f;
inline constexpr float kSheetPadding = 16.0f;
inline constexpr float kSheetSpacing = 12.0f;

inline constexpr float kPaneHeaderBand = 40.0f;
inline constexpr float kPaneHeaderButton = 24.0f;
inline constexpr float kPaneHeaderPadY = 8.0f;
inline constexpr float kPaneHeaderEdgePadding = 16.0f;
inline constexpr float kPaneHeaderSpacing = 8.0f;
inline constexpr float kPaneHeaderTrailingSpacing = 4.0f;
inline constexpr float kPaneHeaderJumpGlyph = 12.0f;

inline constexpr float kBubbleVerbSide = 28.0f;
inline constexpr float kBubbleVerbGlyph = 10.0f;
inline constexpr int kBubbleVerbMax = 6;
inline constexpr float kBubbleVerbBesideBubble = 6.0f;
inline constexpr float kBubbleVerbClusterMaxWidth = 176.0f;

inline float icon_face_plate(float glyph) {
    return std::max(kHitFloor, glyph + 8.0f);
}
}  // namespace control_tokens

// ---------------------------------------------------------------------------
// Shell geometry
// ---------------------------------------------------------------------------
//
// The numbers the card and tab lane draws with. Geometry is the same in both
// defaults except where a name says otherwise; what differs is grounds, shadow
// strength and glass rims.
namespace geometry {
namespace window {
inline constexpr float kInset = 8.0f;
inline constexpr float kFrameRadius = radius::kWindowFrame;
inline constexpr float kTrafficLightCenterY = 24.0f;
inline constexpr float kTrafficLightCloseX = 14.0f;
inline constexpr float kContentLeadingX = 84.0f;
// Inside the card that leaves a 32pt brand row with its content starting 76pt
// in (84 less the 8pt inset), which puts the app icon clear of the traffic
// lights in a row centred on them. 12 is the non-layout arm, and building the
// layout window from it puts the brand under the lights.
inline constexpr float kBrandRowHeight = 32.0f;
inline constexpr float kBrandLeadingInCard = 76.0f;
inline constexpr float kWordmarkMinColumnWidth = 244.0f;
// Not the reference's: it states only the run's origin and centre, and the
// diameter and pitch are the platform's. Hanabi draws its own window, so
// these are hanabi's explicit choice and shouldn't be cited to the reference.
inline constexpr float kTrafficLightDiameterHanabi = 14.0f;
inline constexpr float kTrafficLightPitchHanabi = 23.0f;
}  // namespace window

namespace sidebar {
inline constexpr float kStandardWidth = 280.0f;
inline constexpr float kMinWidth = 200.0f;
inline constexpr float kMaxWidth = 560.0f;
inline constexpr float kRailWidth = 34.0f;
// The ceiling isn't just 560: available width less this per pane group, a
// divider each, and the card inset can narrow it further, never below the
// minimum.
inline constexpr float kPaneFloorForCeiling = 480.0f;
inline constexpr float kResizeHandleHitWidth = 5.0f;
inline constexpr float kResizeHandleLine = 1.0f;
inline constexpr float kResizeHandleRing = 2.0f;
inline constexpr float kResizeKeyStep = 16.0f;
inline constexpr float kResizeBigKeyStep = 64.0f;
inline constexpr float kFooterHeight = 28.0f;
inline constexpr float kFooterButtonWidth = 20.0f;
inline constexpr float kFooterButtonHeight = 24.0f;
inline constexpr float kRailCardTop = 40.0f;

inline float max_width(float available, int pane_groups) {
    if (pane_groups <= 0) return kMaxWidth;
    const float room = available -
                       kPaneFloorForCeiling * static_cast<float>(pane_groups) -
                       static_cast<float>(pane_groups) - window::kInset;
    return std::clamp(room, kMinWidth, kMaxWidth);
}

namespace row {
// One line. The insets and the hover inset pad the content inside the wash;
// the wash itself fills the padded row.
inline constexpr float kPadTop = 5.0f;
inline constexpr float kPadBottom = 5.0f;
inline constexpr float kPadLeading = 8.0f;
inline constexpr float kPadTrailing = 4.0f;
inline constexpr float kHoverInset = 4.0f;
inline constexpr float kMarkWidth = 16.0f;
inline constexpr float kGlyphSpacing = 6.0f;
inline constexpr float kCountColumnWidth = 52.0f;
inline constexpr float kSnippetIndent = 17.0f;
// Row height isn't a constant, and the reference is of two minds about what
// hanabi should do with that. It's the title font's line plus the vertical
// insets, measured through a hidden template; 34 is a placeholder for
// estimates. At 12pt the measured chrome line is 15, which gives 25, and that
// can't be right either — the source comment records the same line reading
// 13, 16 and 18 in three contexts, and the row carries more than its title.
// Nothing here settles it. The sidebar lane should measure the current
// 280x560 crop and write the pitch it finds in this file, with the evidence,
// rather than picking either number because it's written down somewhere.
inline constexpr float kMeasuredHeightPlaceholder = 34.0f;
}  // namespace row

inline constexpr float kSearchPadY = 6.0f;
inline constexpr float kSearchFilterGap = 12.0f;
inline constexpr float kSearchRowGap = 8.0f;
}  // namespace sidebar

namespace tabs {
// Tabs align to the bottom of the strip. The selected shape reaches 9pt past
// its own rect on both sides and curves concavely into the pane, and the
// strip's leading inset is that same 9, so the first tab's foot lands on the
// card edge. Strip, tab and width metrics scale with interface size and
// round; spacing, radii, the foot reach and the shed widths don't.
inline constexpr float kStripHeight = 41.0f;
// Over a backdrop the outer strip sheds its spare 4; painted or classic
// strips keep the token height. The workspace itself starts 20 down, so
// the default strip runs y 20-57 and content starts at 57.
inline constexpr float kStripHeightOverBackdrop = 37.0f;
inline constexpr float kWorkspaceTop = 20.0f;
inline constexpr float kInactiveSeparatorH = 16.0f;
inline constexpr float kInactiveSeparatorMiniH = 14.0f;
inline constexpr float kSelectedHeight = 37.0f;
inline constexpr float kUnselectedHeight = 33.0f;
inline constexpr float kSpacing = 6.0f;
inline constexpr float kFootReach = 9.0f;
inline constexpr float kStripLeadingInset = kFootReach;
// 72 of title, 20 of padding, 6 of spacing.
inline constexpr float kTitleFloor = 72.0f;
inline constexpr float kMinWidth = 98.0f;
inline constexpr float kMaxWidth = 212.0f;
inline constexpr float kGlyphShedWidth = 120.0f;
// A close shed width of 120 exists beside a persistent-close rule that
// ignores width entirely. Selected tabs always show their close; unselected
// ones show it on hover. Inactive tabs are words alone over the solid
// rail, one 1pt separator in the gap and no box at all.
inline constexpr float kStatusDot = 7.0f;
inline constexpr float kPadLeading = 10.0f;
inline constexpr float kPadTrailing = 10.0f;
inline constexpr float kNewTabColumn = kStripHeight;
inline constexpr float kNewTabGlyph = 16.0f;  // bold
inline constexpr float kDragThreshold = 4.0f;

namespace mini {
inline constexpr float kStripHeight = 36.0f;
inline constexpr float kSelectedHeight = 30.0f;
inline constexpr float kUnselectedHeight = 28.0f;
inline constexpr float kSpacing = 5.0f;
inline constexpr float kFootReach = 8.0f;
inline constexpr float kSelectedWidth = 132.0f;
inline constexpr float kUnselectedWidth = 118.0f;
inline constexpr float kToolWidth = 27.0f;
inline constexpr float kAccessoryWidth = 37.0f;
inline constexpr double kFadeStart = 0.94;
inline constexpr float kPadLeading = 9.0f;
inline constexpr float kPadTrailing = 6.0f;
}  // namespace mini
}  // namespace tabs

namespace split {
inline constexpr float kGutter = 8.0f;
inline constexpr float kGrabWidth = 5.0f;
inline constexpr float kGrabHeight = 46.0f;
inline constexpr float kDividerHitThickness = 9.0f;  // at least
inline constexpr float kMinPoints = 140.0f;
inline constexpr double kMinFraction = 0.10;
inline constexpr int kMaxDepth = 36;
inline constexpr double kDragCoalesceSeconds = 0.016;
inline constexpr float kTileSeam = 8.0f;
// Fractions keep every child at the larger of 10% and 140pt where that fits,
// and share equally where it doesn't.
inline float child_floor(float available, int children) {
    if (children <= 0) return available;
    const float wanted =
        std::max(static_cast<float>(kMinFraction) * available, kMinPoints);
    const float equal = available / static_cast<float>(children);
    return wanted * static_cast<float>(children) <= available ? wanted : equal;
}
}  // namespace split

namespace multiplex {
inline constexpr float kMiniInset = 4.0f;
inline constexpr double kMiniTextScale = 0.90;  // through text scale, not a transform
inline constexpr int kGridMaxRows = 4;
inline constexpr int kGridMaxColumns = 4;
inline constexpr float kGridCell = 32.0f;
inline constexpr float kGridGap = 6.0f;
inline constexpr float kGridPickerPadding = 10.0f;
inline constexpr float kEmptyCellInset = 10.0f;
inline constexpr float kEmptyCellSpacing = 10.0f;
}  // namespace multiplex

namespace composer {
// The dock is flush with its pane on every side: no margin, corner, border,
// separator above it, or shadow. Focus washes it rather than ringing it, a
// narrow tile stacks chips over actions rather than dropping controls, and
// the queue has no heading. Hanabi still floats a capsule in conversations,
// so these are the dock lane's numbers rather than a description of today.
inline constexpr float kDockFieldTop = 3.0f;
inline constexpr float kDockFieldMinHeight = 56.0f;
inline constexpr float kDockFieldInset = 2.0f;
inline constexpr float kDockShelfTop = 8.0f;
inline constexpr float kDockStagedRuleTop = 6.0f;
inline constexpr float kDockStackGap = 6.0f;
inline constexpr float kDockToolbarTop = 6.0f;
inline constexpr float kDockToolbarBottom = 8.0f;
inline constexpr float kDockRowLeading = 14.0f;
inline constexpr float kDockRowTrailing = 14.0f;
inline constexpr float kDockActionSide = 24.0f;
inline constexpr float kDockActionGlyph = 14.0f;
inline constexpr float kDockSendGlyph = 12.0f;
inline constexpr float kDockChipGap = 10.0f;
inline constexpr float kDockGroupDividerHeight = 22.0f;
inline constexpr float kDockGroupDividerPadding = 3.0f;
inline constexpr float kDockStackedGap = 6.0f;
inline constexpr float kDockRestingHeight = 98.0f;

// The text view's own insets and heights, which is why they don't match the
// dock's 28pt field floor: the dock frames the field and the text view
// measures inside it.
inline constexpr float kTextInsetX = 4.0f;
inline constexpr float kTextInsetY = 6.0f;
inline constexpr float kTextMinHeight = 46.0f;
inline constexpr float kTextMaxHeight = 120.0f;
inline constexpr float kStripSpacing = 10.0f;
inline constexpr float kStripMinimumGap = 8.0f;
inline constexpr float kStripPadX = 2.0f;
inline constexpr float kStripChipGroupSpacing = 4.0f;

// The conversation capsule December replaced still exists for other hosts, so
// a lane shouldn't delete it while removing it from conversations.
inline constexpr float kCapsuleFieldInset = 6.0f;
inline constexpr float kCapsuleFieldTop = 10.0f;
inline constexpr float kCapsuleFieldMinHeight = 28.0f;
inline constexpr float kCapsuleRowTop = 4.0f;
inline constexpr float kCapsuleRowLeading = 18.0f;
inline constexpr float kCapsuleRowTrailing = 12.0f;
inline constexpr float kCapsuleRowBottom = 12.0f;
inline constexpr float kCapsuleRestingHeight = 88.0f;
}  // namespace composer

namespace new_chat {
inline constexpr float kSideInset = 40.0f;
inline constexpr float kNarrowSideInset = 16.0f;
inline constexpr float kNarrowPane = 600.0f;
inline constexpr float kFormSpacing = 12.0f;
inline constexpr float kSharingMinPaneHeight = 280.0f;
inline constexpr float kHintsMinPaneHeight = 330.0f;
inline constexpr float kHarnessMinPaneHeight = 700.0f;
inline constexpr float kHarnessHintsMinPaneHeight = 780.0f;
inline constexpr float kEmblem = 22.0f;
inline constexpr float kPillHeight = 38.0f;
inline constexpr float kPillEmoji = 15.0f;
inline constexpr float kPillChevron = 10.0f;
inline constexpr float kPillPadLeading = 14.0f;
inline constexpr float kPillPadTrailing = 12.0f;
inline constexpr float kHarnessRowMinHeight = 44.0f;
inline constexpr float kHarnessCardPadding = 12.0f;
inline constexpr float kNameCardPadX = 12.0f;
inline constexpr float kNameCardPadTop = 10.0f;
inline constexpr float kNameCardPadBottom = 18.0f;
inline constexpr float kNameWellPadX = 8.0f;
inline constexpr float kNameWellPadY = 6.0f;
inline constexpr double kNameBorderOpacity = 0.25;
inline constexpr float kHintSpacing = 14.0f;
inline constexpr float kHintKeycapGap = 5.0f;

// The column stops growing at 720 until the pane is wide enough that 65%
// overtakes that, then grows again.
inline float column(float available) {
    return std::max(std::min(available, 720.0f), available * 0.65f);
}
inline float side_inset(float pane_width) {
    return pane_width < kNarrowPane ? kNarrowSideInset : kSideInset;
}

namespace capsule {
// Liquid glass isn't a token: the geometry and the fallback are here and the
// material isn't. Hanabi draws the reference's own fallback arm and says so in
// code, rather than chasing a system material with a percentage.
inline constexpr float kOuterInset = 8.0f;
inline constexpr float kFieldTop = 15.0f;
inline constexpr float kFieldMinHeight = 83.0f;
inline constexpr float kRowHeight = 34.0f;
inline constexpr float kRowLeading = 12.0f;
inline constexpr float kRowTrailing = 4.0f;
inline constexpr float kRowSpacing = 6.0f;
inline constexpr float kIconButton = 32.0f;
inline constexpr float kSendSide = 34.0f;
inline constexpr float kAttachGlyph = 15.0f;
inline constexpr float kSendGlyph = 14.0f;
inline constexpr double kFallbackFillReduceTransparency = 1.0;
inline constexpr double kFallbackRimReduceTransparency = 0.12;
inline constexpr double kFallbackFill = 0.90;
inline constexpr double kFallbackRim = 0.08;
}  // namespace capsule
}  // namespace new_chat

namespace transcript {
inline constexpr float kBubblePadX = 12.0f;
inline constexpr float kBubblePadY = 9.0f;
inline constexpr double kMessageLaneShare = 0.80;
inline constexpr float kRowCardSpacing = 2.0f;
inline constexpr float kTableHeaderPadY = 6.0f;
inline constexpr float kTableCellPadX = 8.0f;
inline constexpr float kTableCellPadY = 4.0f;
// The web look's metrics, which a theme or a switch can select. Its 72.25%
// lane is 0.85 squared in the source rather than a chosen number.
inline constexpr float kWebBubblePadX = 16.0f;
inline constexpr float kWebBubblePadY = 10.0f;
inline constexpr float kWebBubbleRadius = 22.0f;
inline constexpr double kWebMessageLaneShare = 0.85 * 0.85;
inline constexpr float kWebComposerFont = 15.0f;
inline constexpr float kWebComposerRadius = 30.0f;
}  // namespace transcript

// Settings belongs to the platform more than to the reference: grouped-form
// insets, card radius, row height, separators and switch size are
// runtime-derived, and its system-colour fills depend on the running
// appearance. Only the window is the reference's own number here.
namespace settings {
inline constexpr float kWindowWidth = 573.0f;
inline constexpr float kWindowHeight = 823.0f;
}  // namespace settings

namespace palette {
inline constexpr float kWidth = 620.0f;
}  // namespace palette
}  // namespace geometry

namespace motion {
// One curve carries almost everything, and 180ms is what a call site gets when
// it doesn't name a duration.
inline constexpr std::array<double, 4> kHouseCurve{0.44, 0.07, 0.16, 1.0};
inline constexpr double kCommonSeconds = 0.180;
inline constexpr double kTabSeconds = 0.180;
inline constexpr double kTabDragSpringResponse = 0.24;
inline constexpr double kTabDragSpringDamping = 0.88;
inline constexpr float kTabDragDeadband = 8.0f;
inline constexpr double kHoverTurnInSeconds = 0.200;
inline constexpr double kHoverTurnOutSeconds = 0.150;
inline constexpr double kHoverTurnSwapSeconds = 0.050;
inline constexpr double kHoverGearDegrees = 90.0;
inline constexpr double kHoverPlusDegrees = 90.0;
inline constexpr double kHoverMemoryDegrees = -12.0;
// The hover plate scales to 0.94 while hovered, which is a press-in rather
// than a lift despite the name.
inline constexpr double kHoverPlateInSeconds = 0.160;
inline constexpr double kHoverPlateOutSeconds = 0.200;
inline constexpr double kHoverPlateReduceMotionSeconds = 0.120;
inline constexpr double kSidebarPulseRiseSeconds = 0.140;
inline constexpr double kSidebarPulseSettleSeconds = 0.120;
inline constexpr double kSidebarPulsePeakScale = 1.28;
inline constexpr double kSidebarPulseCoalesceSeconds = 2.0;
// Pane zoom isn't one transition. A portal rect runs from the real tile
// to the workspace over a snapshot, and a crossfade from 55% opacity
// covers a capture that came back blank. Both spend the reader's panel
// duration (util/reading_prefs.h) when the app builds them, and Reduce
// Motion spends none of it; the two numbers below are what a transition
// built without that duration -- a test, mostly -- still falls back to.
inline constexpr double kPaneZoomPortalSeconds = 0.240;
inline constexpr double kPaneZoomCrossFadeSeconds = 0.120;
inline constexpr double kPaneZoomCrossFadeFrom = 0.55;
inline constexpr float kPaneZoomPortalRadius = 12.0f;
// One deliberate pinch should fire its one level without a second push, so
// the threshold is 0.22 and a latch -- not a hysteresis band -- stops the
// rest of the gesture. The latch releases on an idle gap, and a cooldown
// keeps a step from being followed straight by another.
inline constexpr double kPinchThreshold = 0.22;
inline constexpr double kPinchCooldownSeconds = 0.7;
inline constexpr double kPinchIdleGapSeconds = 0.15;
// The tile a pinch is about to dive into: an accent border at radius 10
// that firms from 2 to 4 points and 45% to 100% with the gesture, the name
// in a capsule 6 from the top.
inline constexpr float kPinchPreviewRadius = 10.0f;
inline constexpr double kPinchPreviewBorderBase = 2.0;
inline constexpr double kPinchPreviewBorderGain = 2.0;
inline constexpr double kPinchPreviewAlphaBase = 0.45;
inline constexpr double kPinchPreviewAlphaGain = 0.55;
inline constexpr double kPaneZoomMinimapShowSeconds = 1.9;
inline constexpr double kCopiedSeconds = 1.5;
inline constexpr double kAnimatedRimLapSeconds = 4.0;

// The house curve, evaluated. A cubic Bezier with endpoints (0,0) and (1,1)
// needs its parameter solved from x before y means anything.
inline double house(double x) {
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    const auto axis = [](double t, double a, double b) {
        const double u = 1.0 - t;
        return 3.0 * u * u * t * a + 3.0 * u * t * t * b + t * t * t;
    };
    double low = 0.0;
    double high = 1.0;
    for (int i = 0; i < 32; ++i) {
        const double mid = (low + high) / 2.0;
        if (axis(mid, kHouseCurve[0], kHouseCurve[2]) < x)
            low = mid;
        else
            high = mid;
    }
    return axis((low + high) / 2.0, kHouseCurve[1], kHouseCurve[3]);
}
}  // namespace motion

namespace transparency {
inline constexpr int kWindowOpacityMinPercent = 30;
inline constexpr int kWindowOpacityMaxPercent = 100;
inline constexpr int kWindowOpacityDefaultPercent = 100;
inline constexpr float kBlurRadiusMin = 1.0f;
inline constexpr float kBlurRadiusMax = 40.0f;
inline constexpr float kBlurRadiusDefault = 12.0f;
inline constexpr double kBackdropGroundFloor = 0.60;
// Bands, not answers: the resolved value comes from the legibility maths in
// color_math.h. The light default's dock sits at its ceiling rather than in
// the middle, and the sidebar doesn't follow the composer's lighter light
// range, deliberately, so the column never drops below 88%.
inline constexpr std::array<double, 2> kSidebarSettingsBand{0.88, 0.92};
inline constexpr std::array<double, 2> kComposerStripDarkBand{0.88, 0.92};
inline constexpr std::array<double, 2> kComposerStripLightBand{0.82, 0.86};
inline constexpr std::array<double, 2> kDockDarkBand{0.82, 0.86};
inline constexpr std::array<double, 2> kDockLightBand{0.76, 0.80};
inline constexpr double kBubbleTarget = 1.0;
inline constexpr double kWellOverStrip = 0.50;
inline constexpr double kShaderEverydayCeiling = 0.40;
inline constexpr double kShaderTint = 0.75;
inline constexpr double kShaderGroundDark = 0.35;
inline constexpr double kShaderGroundLight = 0.65;
}  // namespace transparency

}  // namespace theme
