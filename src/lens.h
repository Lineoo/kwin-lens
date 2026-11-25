/*
    kwin-lens - a custom circular magnifying lens for KWin 6

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <effect/effect.h>
#include <core/rect.h>

#include <QList>
#include <QPointF>
#include <QSize>
#include <QString>

#include <chrono>
#include <memory>

class QAction;

namespace KWin
{

    class GLFramebuffer;
    class GLShader;
    class GLTexture;
    class LensAxisFilter;
    struct PointerAxisEvent;

    /**
     * LensEffect draws a circular magnifying glass that follows the mouse cursor.
     *
     * It is deliberately small and self-contained: it blits the area of the current
     * frame underneath the lens into an offscreen texture, then paints that texture
     * back on screen through a custom fragment shader that cuts it into a circle,
     * adds a glass rim and a hint of radial chromatic aberration.
     *
     * Everything that makes the lens "custom" lives in the two shader sources at the
     * top of lens.cpp.
     */
    class LensEffect : public Effect
    {
        Q_OBJECT

    public:
        LensEffect();
        ~LensEffect() override;

        void reconfigure(ReconfigureFlags flags) override;
        void prePaintScreen(ScreenPrePaintData &data) override;
        bool paintScreen(const RenderTarget &renderTarget, const RenderViewport &viewport,
                         int mask, const Region &deviceRegion, LogicalOutput *screen) override;
        void postPaintScreen() override;
        bool isActive() const override;

        bool handleAxisEvent(PointerAxisEvent *event);

    private:
        // Glass is the magnifying-glass look; Plain has no decoration at all;
        // Warp is Plain plus a fisheye falloff that blends into 1x at the rim.
        enum class Style {
            Glass,
            Plain,
            Warp,
        };

        void loadConfig();
        void setupActions();

        void toggle();
        void setLensEnabled(bool enabled);
        void setZoomTarget(qreal zoom);
        bool lensEnabled() const;

        void zoomIn();
        void zoomOut();
        void radiusUp();
        void radiusDown();
        void cycleStyle(int step);

        void slotMouseChanged(const QPointF &pos, const QPointF &oldPos,
                              Qt::MouseButtons buttons, Qt::MouseButtons oldButtons,
                              Qt::KeyboardModifiers modifiers, Qt::KeyboardModifiers oldModifiers);
        void slotWindowAdded(EffectWindow *window);
        void slotWindowDamaged();

        void advanceAnimation(double dt);
        void updateTargetCenter();
        void registerScrollShortcuts();
        void registerPinchShortcut();
        void applyZoom(qreal factor);
        void applyRadius(qreal factor);

        qreal radius() const;
        RectF lensRect() const;   // global logical coordinates
        Rect repaintRect() const; // lens + shadow margin, integer
        bool ensureResources(const RenderViewport &viewport, const QSize &size);

        // Default zoom level restored when the lens is turned back on. It is
        // kept separate from the current zoom because turning the lens off
        // drives the zoom down to 1.0, which would otherwise erase it.
        qreal m_defaultZoom = 2.5;

        // Zoom is the only state that decides whether the effect is active:
        // 1.0 means off, anything above 1.0 means on.
        qreal m_zoom = 1.0;
        qreal m_targetZoom = 1.0;
        // Half-width of the screen area the lens captures. It is what zooming
        // keeps constant: the on-screen radius is m_sourceRadius * m_zoom, so
        // the lens grows while the magnification goes up.
        qreal m_sourceRadius = 96.0;
        qreal m_targetSourceRadius = 96.0;
        Style m_style = Style::Glass;

        QPointF m_center;
        QPointF m_targetCenter;
        bool m_animating = false;

        std::chrono::steady_clock::time_point m_lastFrame;
        bool m_hasLastFrame = false;
        Rect m_lastRepaintRect;

        std::unique_ptr<GLShader> m_lensShader;
        std::unique_ptr<GLShader> m_shadowShader;
        std::unique_ptr<GLTexture> m_texture;
        std::unique_ptr<GLFramebuffer> m_fbo;

        std::unique_ptr<QAction> m_toggleAction;
        std::unique_ptr<QAction> m_zoomInAction;
        std::unique_ptr<QAction> m_zoomOutAction;
        std::unique_ptr<QAction> m_radiusUpAction;
        std::unique_ptr<QAction> m_radiusDownAction;
        std::unique_ptr<QAction> m_pinchAction;
        std::unique_ptr<QAction> m_styleNextAction;
        std::unique_ptr<QAction> m_stylePrevAction;

        qreal m_lastPinchProgress = -1.0;
        qreal m_lastPinchSign = 0.0;

        std::unique_ptr<LensAxisFilter> m_axisFilter;
        QList<Qt::KeyboardModifiers> m_axisModifiers;
        qreal m_axisAccumulator = 0.0;
    };

} // namespace KWin
