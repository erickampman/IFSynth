// TitleText.hpp — the "IFSynth" wordmark: "IFS" and "ynth" drawn in two accent colors using the
// embedded Almendra display font (see EmbeddedResources.hpp / Resources/Almendra-Regular.ttf).
// Sits between the logo and the Preset dropdown in the top strip. Not interactive.

#ifndef IFSYNTH_TITLETEXT_HPP
#define IFSYNTH_TITLETEXT_HPP

#include "NanoVG.hpp"
#include "uw/dgl/VersionText.hpp"   // uw-core: the version after the wordmark

#include <string>

START_NAMESPACE_DGL

class TitleText : public NanoSubWidget
{
public:
    TitleText(Widget* parent, const uchar* fontData, uint fontDataSize, Color colorA, Color colorB)
        : NanoSubWidget(parent), fColorA(colorA), fColorB(colorB)
    {
        createFontFromMemory("Almendra", fontData, fontDataSize, false);
        fHasSans = loadSharedResources();   // DGL's DejaVu Sans, for the version
    }

    void setFontSize(float pt) { fFontSize = pt; }
    // The version shown after the wordmark (uw-core's cmake/UwVersion.cmake), in the slot's
    // width: the layout reserves room for it.
    void setVersion(const char* version) { fVersion = version; }

protected:
    void onNanoDisplay() override
    {
        fontFace("Almendra");
        fontSize(fFontSize);
        textAlign(ALIGN_LEFT | ALIGN_MIDDLE);
        const float baseY = getHeight() * 0.5f;

        fillColor(fColorA);
        text(0.0f, baseY, fPartA.c_str(), nullptr);

        // "ynth" starts right where "IFS" actually ended (measured, not assumed), so the two
        // colors read as one continuous word rather than two separately-kerned pieces.
        Rectangle<float> boundsA;
        textBounds(0.0f, baseY, fPartA.c_str(), nullptr, boundsA);
        const float xB = boundsA.getX() + boundsA.getWidth();

        fillColor(fColorB);
        const float end = text(xB, baseY, fPartB.c_str(), nullptr);

        if (fHasSans && !fVersion.empty())
        {
            const float k = fFontSize / 48.0f;   // the wordmark's scale
            fontFace(NANOVG_DEJAVU_SANS_TTF);
            uwversion::drawAt(*this, end + 8.0f * k, baseY + 6.0f * k, fVersion.c_str(), 12.0f * k,
                              static_cast<float>(getWidth()), Color(150, 154, 162));
        }
    }

private:
    Color fColorA, fColorB;
    float fFontSize = 48.0f;
    bool  fHasSans  = false;
    std::string fVersion;
    const std::string fPartA = "IFS";
    const std::string fPartB = "ynth";

    DISTRHO_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TitleText)
};

END_NAMESPACE_DGL

#endif // IFSYNTH_TITLETEXT_HPP
