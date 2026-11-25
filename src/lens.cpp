/*
    kwin-lens - a custom circular magnifying lens for KWin 6

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "lens.h"

#include <KGlobalAccel>
#include <KSharedConfig>

#include <QAction>
#include <QDebug>
#include <QLineF>

#include <epoxy/gl.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "core/output.h"
#include "input.h"
#include "input_event.h"
#include "core/rendertarget.h"
#include "core/renderviewport.h"
#include "effect/effecthandler.h"
#include "opengl/glframebuffer.h"
#include "opengl/glshader.h"
#include "opengl/glshadermanager.h"
#include "opengl/gltexture.h"
#include "opengl/glvertexbuffer.h"

namespace KWin
{

    namespace
    {

        constexpr qreal kDefaultZoom = 2.5;
        constexpr qreal kDefaultRadius = 240.0;
        constexpr char kVersionString[] = "0.3";
        constexpr qreal kMinZoom = 1.0;
        constexpr qreal kMaxZoom = 12.0;
        constexpr qreal kMinRadius = 80.0;
        constexpr qreal kMaxRadius = 600.0;

        // Indexed by LensEffect::Style.
        constexpr std::array<const char *, 3> kStyleNames{"Glass", "Plain", "Warp"};

        // Extra logical pixels around the lens used by the drop shadow.
        constexpr qreal kShadowMargin = 24.0;

        // ---------------------------------------------------------------------------
        // Shaders.
        //
        // KWin's GLShader prepends the "#version" line itself and binds the "position"
        // and "texcoord" vertex attributes, so these sources must not declare a version.
        // ---------------------------------------------------------------------------

        Qt::KeyboardModifiers parseModifiers(const QString &spec)
        {
            Qt::KeyboardModifiers modifiers;
            const QStringList parts = spec.split(QLatin1Char('+'), Qt::SkipEmptyParts);
            for (const QString &raw : parts)
            {
                const QString part = raw.trimmed();
                if (part.compare(QLatin1String("shift"), Qt::CaseInsensitive) == 0)
                {
                    modifiers |= Qt::ShiftModifier;
                }
                else if (part.compare(QLatin1String("control"), Qt::CaseInsensitive) == 0 || part.compare(QLatin1String("ctrl"), Qt::CaseInsensitive) == 0)
                {
                    modifiers |= Qt::ControlModifier;
                }
                else if (part.compare(QLatin1String("alt"), Qt::CaseInsensitive) == 0)
                {
                    modifiers |= Qt::AltModifier;
                }
                else if (part.compare(QLatin1String("meta"), Qt::CaseInsensitive) == 0 || part.compare(QLatin1String("super"), Qt::CaseInsensitive) == 0)
                {
                    modifiers |= Qt::MetaModifier;
                }
            }
            return modifiers;
        }

        constexpr char kVertexShader[] = R"GLSL(
in vec4 position;
in vec4 texcoord;
out vec2 texcoord0;
uniform mat4 modelViewProjectionMatrix;

void main()
{
    texcoord0 = texcoord.st;
    gl_Position = modelViewProjectionMatrix * position;
}
)GLSL";

        constexpr char kLensShader[] = R"GLSL(
uniform sampler2D sampler;
uniform float uAberration;   // radial RGB split, in lens-diameter units
uniform float uRimStrength;
uniform vec4 uRimColor;
uniform float uEdgeShade;    // darkening towards the glass edge
uniform float uWarp;         // 0 = flat zoom, 1 = blend to 1x at the rim
uniform vec2 uUvOffset;      // capture rectangle in texture coordinates
uniform vec2 uUvScale;
uniform vec4 uUvBounds;      // texel centres of the captured part of the texture
uniform float uZoom;         // current magnification, 1.0 means no zoom left
in vec2 texcoord0;
out vec4 fragColor;

void main()
{
    // Dissolve the glass look (aberration, rim, edge darkening) as the lens
    // zooms back towards 1.0. The magnified content itself already converges
    // to the unmagnified screen, so by the time zoom hits 1.0 there is nothing
    // left that could pop away when the effect automatically turns itself off.
    float detail = smoothstep(1.0, 1.3, uZoom);

    vec2 p = texcoord0 * 2.0 - 1.0;
    float r = length(p);

    // Antialiased circular mask. fwidth() keeps the edge exactly one pixel wide
    // regardless of the lens size or of the output scale factor.
    float aa = max(fwidth(r) * 1.25, 1e-4);
    float mask = 1.0 - smoothstep(1.0 - aa, 1.0, r);
    if (mask <= 0.0) {
        discard;
    }

    vec2 dir = r > 1e-5 ? p / r : vec2(0.0);

    // Radial scale from the lens centre to its rim. Flat sampling is 1.0.
    // The warped profile keeps the 1x magnification over the inner 60% of the
    // radius, then compresses the outer ring so that the rim lands exactly on
    // the plain desktop (1x scale and 1x position), which makes the edge
    // continuous with the screen around it.
    float b = 1.0 / uZoom;
    float a = 1.0 - b;
    const float r0 = 0.6;
    const float q = 0.9231;
    float w = b;
    if (r > r0) {
        float t = (r - r0) / (1.0 - r0);
        // Second factor is normalised so that g(1) = 1 for any zoom.
        float g = b * r + a * (0.5 * t * t - q * t * t * t / 3.0) / (0.5 - q / 3.0);
        w = g / r;
    }
    w = mix(1.0, w, uWarp);

    // The captured texture may only cover the part of the lens that was on
    // screen, and may be padded up to the texture-size alignment. The uniforms
    // map a normalized source offset (p * w) onto that capture.
    vec2 source = p * w;
    vec2 uv = uUvOffset + source * uUvScale;

    // Chromatic aberration that grows towards the edge, like a real lens.
    // Scaling with uUvScale keeps its on-screen size constant.
    float ca = uAberration * r * r * detail;
    vec2 caOffset = dir * (ca / uZoom) * uUvScale;

    // Clamp to the texel centres of the captured area: the padding past the
    // alignment is never written, and screen edges must replicate, not bleed.
    vec2 lo = uUvBounds.xy;
    vec2 hi = uUvBounds.zw;
    vec3 col;
    col.r = texture(sampler, clamp(uv + caOffset, lo, hi)).r;
    col.g = texture(sampler, clamp(uv, lo, hi)).g;
    col.b = texture(sampler, clamp(uv - caOffset, lo, hi)).b;

    // Glass rim: a thin, slightly soft highlight just inside the edge.
    float rim = smoothstep(0.976, 0.992, r) * (1.0 - smoothstep(0.9975, 1.0, r));
    col += uRimColor.rgb * (rim * uRimStrength * detail);

    // Very subtle darkening at the edge gives the lens some depth.
    col *= 1.0 - uEdgeShade * smoothstep(0.972, 1.0, r) * detail;

    fragColor = vec4(col * mask, mask);
}
)GLSL";

        constexpr char kShadowShader[] = R"GLSL(
uniform float uShadowAlpha;
uniform float uZoom;         // current magnification, 1.0 means no zoom left
in vec2 texcoord0;
out vec4 fragColor;

void main()
{
    // The shadow belongs to the glass rim; fade it together with the rim while
    // the lens zooms back to 1.0 instead of removing it in a single frame.
    float detail = smoothstep(1.0, 1.3, uZoom);

    vec2 p = texcoord0 * 2.0 - 1.0;
    float r = length(p);
    float a = 1.0 - smoothstep(0.72, 1.0, r);
    a *= a;
    fragColor = vec4(0.0, 0.0, 0.0, a * uShadowAlpha * detail);
}
)GLSL";

        // A quad in texture-local coordinates, matching what GLTexture::render() does:
        // positions are relative to the top-left corner, texcoords are pre-transformed by
        // "texMatrix" so that the Y-flip of the offscreen texture is taken into account.
        std::array<GLVertex2D, 4> makeQuad(const QSizeF &size, const QMatrix4x4 &texMatrix)
        {
            const QPointF t0 = texMatrix.map(QPointF(0.0, 0.0));
            const QPointF t1 = texMatrix.map(QPointF(0.0, 1.0));
            const QPointF t2 = texMatrix.map(QPointF(1.0, 0.0));
            const QPointF t3 = texMatrix.map(QPointF(1.0, 1.0));

            return {{
                {.position = QVector2D(0.0f, 0.0f), .texcoord = QVector2D(t0)},
                {.position = QVector2D(0.0f, float(size.height())), .texcoord = QVector2D(t1)},
                {.position = QVector2D(float(size.width()), 0.0f), .texcoord = QVector2D(t2)},
                {.position = QVector2D(float(size.width()), float(size.height())), .texcoord = QVector2D(t3)},
            }};
        }

    } // namespace

    /**
     * Feeds pointer axis events straight to the effect.
     *
     * KWin's own registerAxisShortcut() matches modifiers by exact equality and
     * only the first matching registration ever fires, which made the wheel
     * shortcuts unreliable next to the built-in magnifier. This filter is installed
     * before KWin's global shortcut filter and only swallows events it handles.
     */
    class LensAxisFilter : public InputEventFilter
    {
    public:
        explicit LensAxisFilter(LensEffect *effect)
            : InputEventFilter(InputFilterOrder::GlobalShortcut), m_effect(effect)
        {
        }

        bool pointerAxis(PointerAxisEvent *event) override
        {
            return m_effect->handleAxisEvent(event);
        }

    private:
        LensEffect *m_effect;
    };

    LensEffect::LensEffect()
    {
        loadConfig();

        m_center = cursorPos();
        m_targetCenter = m_center;

        // Debug/testing aid: start with the lens visible at the default zoom
        // instead of at 1.0 (which means disabled).
        const bool startActive = KSharedConfig::openConfig()
                                     ->group(QStringLiteral("Effect-kwin_lens"))
                                     .readEntry("StartActive", false);
        m_zoom = startActive ? m_defaultZoom : kMinZoom;
        m_targetZoom = m_zoom;

        setupActions();

        if (InputRedirection *redirection = input())
        {
            m_axisFilter = std::make_unique<LensAxisFilter>(this);
            redirection->installInputEventFilter(m_axisFilter.get());
        }

        qWarning() << "kwin_lens: build" << kVersionString << "loaded";

        connect(effects, &EffectsHandler::mouseChanged, this, &LensEffect::slotMouseChanged);
        connect(effects, &EffectsHandler::windowAdded, this, &LensEffect::slotWindowAdded);

        const auto windows = effects->stackingOrder();
        for (EffectWindow *window : windows)
        {
            slotWindowAdded(window);
        }
    }

    LensEffect::~LensEffect() = default;

    void LensEffect::loadConfig()
    {
        // Optional overrides live in ~/.config/kwinrc, for example:
        //   [Effect-kwin_lens]
        //   Zoom=3.0
        //   Radius=260
        //   Style=Plain
        const KConfigGroup group = KSharedConfig::openConfig()->group(QStringLiteral("Effect-kwin_lens"));
        // Keep the configured default zoom separate from the current zoom: it
        // is the value Meta+Alt+Z restores after the lens was driven to 1.0.
        m_defaultZoom = std::clamp(group.readEntry("Zoom", kDefaultZoom), kMinZoom, kMaxZoom);
        // Radius is the on-screen size at the default zoom; the captured source
        // area is what stays fixed while zooming, so store that instead.
        m_sourceRadius = std::clamp(group.readEntry("Radius", kDefaultRadius) / m_defaultZoom,
                                    kMinRadius, kMaxRadius);
        m_targetSourceRadius = m_sourceRadius;
        const QString style = group.readEntry("Style", QStringLiteral("Glass"));
        m_style = Style::Glass;
        for (int i = 0; i < int(kStyleNames.size()); ++i)
        {
            if (style.compare(QLatin1String(kStyleNames[i]), Qt::CaseInsensitive) == 0)
            {
                m_style = Style(i);
            }
        }
    }

    void LensEffect::setupActions()
    {
        m_toggleAction = std::make_unique<QAction>();
        m_toggleAction->setObjectName(QStringLiteral("LensToggle"));
        m_toggleAction->setText(QStringLiteral("Toggle Lens"));
        connect(m_toggleAction.get(), &QAction::triggered, this, &LensEffect::toggle);
        KGlobalAccel::setGlobalShortcut(m_toggleAction.get(),
                                        QKeySequence(Qt::META | Qt::ALT | Qt::Key_Z));

        m_zoomInAction = std::make_unique<QAction>();
        m_zoomInAction->setObjectName(QStringLiteral("LensZoomIn"));
        m_zoomInAction->setText(QStringLiteral("Zoom Lens In"));
        connect(m_zoomInAction.get(), &QAction::triggered, this, &LensEffect::zoomIn);
        KGlobalAccel::setGlobalShortcut(m_zoomInAction.get(),
                                        QKeySequence(Qt::META | Qt::ALT | Qt::Key_Equal));

        m_zoomOutAction = std::make_unique<QAction>();
        m_zoomOutAction->setObjectName(QStringLiteral("LensZoomOut"));
        m_zoomOutAction->setText(QStringLiteral("Zoom Lens Out"));
        connect(m_zoomOutAction.get(), &QAction::triggered, this, &LensEffect::zoomOut);
        KGlobalAccel::setGlobalShortcut(m_zoomOutAction.get(),
                                        QKeySequence(Qt::META | Qt::ALT | Qt::Key_Minus));

        m_radiusUpAction = std::make_unique<QAction>();
        m_radiusUpAction->setObjectName(QStringLiteral("LensRadiusUp"));
        m_radiusUpAction->setText(QStringLiteral("Increase Lens Size"));
        connect(m_radiusUpAction.get(), &QAction::triggered, this, &LensEffect::radiusUp);

        m_radiusDownAction = std::make_unique<QAction>();
        m_radiusDownAction->setObjectName(QStringLiteral("LensRadiusDown"));
        m_radiusDownAction->setText(QStringLiteral("Decrease Lens Size"));
        connect(m_radiusDownAction.get(), &QAction::triggered, this, &LensEffect::radiusDown);

        m_styleNextAction = std::make_unique<QAction>();
        m_styleNextAction->setObjectName(QStringLiteral("LensStyleNext"));
        m_styleNextAction->setText(QStringLiteral("Next Lens Style"));
        connect(m_styleNextAction.get(), &QAction::triggered, this, [this]()
                { cycleStyle(1); });
        KGlobalAccel::setGlobalShortcut(m_styleNextAction.get(),
                                        QKeySequence(Qt::META | Qt::ALT | Qt::Key_PageDown));

        m_stylePrevAction = std::make_unique<QAction>();
        m_stylePrevAction->setObjectName(QStringLiteral("LensStylePrev"));
        m_stylePrevAction->setText(QStringLiteral("Previous Lens Style"));
        connect(m_stylePrevAction.get(), &QAction::triggered, this, [this]()
                { cycleStyle(-1); });
        KGlobalAccel::setGlobalShortcut(m_stylePrevAction.get(),
                                        QKeySequence(Qt::META | Qt::ALT | Qt::Key_PageUp));

        registerScrollShortcuts();
        registerPinchShortcut();
    }

    void LensEffect::registerScrollShortcuts()
    {
        // KWin matches axis shortcuts by exact modifier equality, and the built-in
        // magnifier uses Meta+Control, so register that one as well. Both can be
        // overridden with [Effect-kwin_lens] AxisModifiers=Meta+Alt,Meta+Control
        const KConfigGroup group = KSharedConfig::openConfig()->group(QStringLiteral("Effect-kwin_lens"));
        const QString spec = group.readEntry("AxisModifiers", QStringLiteral("Meta+Alt"));

        m_axisModifiers.clear();
        const Qt::KeyboardModifiers modifiers = parseModifiers(spec);
        if (modifiers == Qt::KeyboardModifiers())
        {
            qWarning() << "kwin_lens: ignoring invalid AxisModifiers entry" << spec;
            return;
        }
        if (!m_axisModifiers.contains(modifiers))
        {
            m_axisModifiers.append(modifiers);
        }
        effects->registerAxisShortcut(modifiers, PointerAxisUp, m_zoomInAction.get());
        effects->registerAxisShortcut(modifiers, PointerAxisDown, m_zoomOutAction.get());
        effects->registerAxisShortcut(modifiers | Qt::ShiftModifier, PointerAxisUp, m_radiusUpAction.get());
        effects->registerAxisShortcut(modifiers | Qt::ShiftModifier, PointerAxisDown, m_radiusDownAction.get());
    }

    void LensEffect::registerPinchShortcut()
    {
        m_pinchAction = std::make_unique<QAction>();
        m_pinchAction->setObjectName(QStringLiteral("LensPinch"));
        connect(m_pinchAction.get(), &QAction::triggered, this, [this]()
                {
        m_lastPinchProgress = -1.0;
        m_lastPinchSign = 0.0; });

        auto makeCallback = [this](qreal sign)
        {
            return [this, sign](qreal progress)
            {
                if (m_lastPinchSign != sign || m_lastPinchProgress < 0.0)
                {
                    m_lastPinchSign = sign;
                    m_lastPinchProgress = progress;
                    return;
                }
                const qreal delta = progress - m_lastPinchProgress;
                m_lastPinchProgress = progress;
                if (qFuzzyIsNull(delta))
                {
                    return;
                }
                applyZoom((1.0 + sign * delta * 2.0));
            };
        };

        effects->registerTouchpadPinchShortcut(PinchDirection::Expanding, 3, m_pinchAction.get(), makeCallback(1.0));
        effects->registerTouchpadPinchShortcut(PinchDirection::Contracting, 3, m_pinchAction.get(), makeCallback(-1.0));
    }

    void LensEffect::reconfigure(ReconfigureFlags flags)
    {
        Q_UNUSED(flags)
        // Do not disturb a lens the user is actively using.
        if (!isActive())
        {
            loadConfig();
        }
    }

    bool LensEffect::isActive() const
    {
        // Zoom is the single source of truth for whether the effect runs.
        // The target keeps the effect alive while it animates down to 1.0 and
        // the current zoom keeps it alive while it animates away from 1.0.
        return m_targetZoom > kMinZoom || m_zoom > kMinZoom;
    }

    bool LensEffect::lensEnabled() const
    {
        return m_targetZoom > kMinZoom;
    }

    void LensEffect::setLensEnabled(bool enabled)
    {
        if (enabled)
        {
            // Idempotent: enabling an already enabled lens must not discard a
            // zoom the user has dialed in with the wheel.
            if (!lensEnabled())
            {
                setZoomTarget(m_defaultZoom);
            }
            return;
        }

        setZoomTarget(kMinZoom);
    }

    void LensEffect::toggle()
    {
        // Express the desired state instead of flipping a separate flag; the
        // actual transition goes through the idempotent setters below.
        setLensEnabled(!lensEnabled());
    }

    void LensEffect::setZoomTarget(qreal zoom)
    {
        qreal target = std::clamp(zoom, kMinZoom, kMaxZoom);
        // Treat values that are only a rounding error above 1.0 as fully off,
        // otherwise zooming out could leave the effect active forever.
        if (qFuzzyCompare(target, kMinZoom))
        {
            target = kMinZoom;
        }

        if (qFuzzyCompare(target, m_targetZoom))
        {
            return;
        }

        const bool wasActive = isActive();
        m_targetZoom = target;

        if (!wasActive)
        {
            // Entering the active state: attach the lens to the cursor and
            // drop the animation bookkeeping of the previous session.
            m_center = cursorPos();
            m_targetCenter = m_center;
            m_animating = false;
            m_hasLastFrame = false;
            m_lastRepaintRect = Rect();
        }

        effects->addRepaint(repaintRect());
    }

    void LensEffect::applyZoom(qreal factor)
    {
        // The wheel always zooms from the current target zoom. When the lens
        // is off that target is 1.0, so zooming in grows it up from 1.0.
        // radius() follows the zoom, so the captured source range stays put.
        setZoomTarget(m_targetZoom * factor);
    }

    void LensEffect::applyRadius(qreal factor)
    {
        if (!isActive()) return;
        const qreal previous = m_targetSourceRadius;
        m_targetSourceRadius = std::clamp(m_targetSourceRadius * factor, kMinRadius, kMaxRadius);
        if (!qFuzzyCompare(previous, m_targetSourceRadius))
        {
            effects->addRepaint(repaintRect());
        }
    }

    void LensEffect::zoomIn()
    {
        applyZoom(1.15);
    }

    void LensEffect::zoomOut()
    {
        applyZoom(1.0 / 1.15);
    }

    void LensEffect::radiusUp()
    {
        applyRadius(1.1);
    }

    void LensEffect::radiusDown()
    {
        applyRadius(1.0 / 1.1);
    }

    void LensEffect::cycleStyle(int step)
    {
        const int count = int(kStyleNames.size());
        m_style = Style((int(m_style) + step + count) % count);

        KConfigGroup group = KSharedConfig::openConfig()->group(QStringLiteral("Effect-kwin_lens"));
        group.writeEntry("Style", QString::fromLatin1(kStyleNames[int(m_style)]));
        group.sync();

        if (isActive())
        {
            effects->addRepaint(repaintRect());
        }
    }

    bool LensEffect::handleAxisEvent(PointerAxisEvent *event)
    {
        if (event->orientation != Qt::Vertical || m_axisModifiers.isEmpty())
        {
            return false;
        }

        const Qt::KeyboardModifiers modifiers = event->modifiers & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
        const bool withShift = modifiers & Qt::ShiftModifier;
        const Qt::KeyboardModifiers plainModifiers = modifiers & ~Qt::ShiftModifier;

        if (!m_axisModifiers.contains(plainModifiers) || qFuzzyIsNull(event->delta))
        {
            return false;
        }

        // High resolution wheels and touchpads send fractional deltas.
        m_axisAccumulator += std::abs(event->delta);
        if (m_axisAccumulator < 1.0)
        {
            return true;
        }
        m_axisAccumulator = 0.0;

        if (withShift)
        {
            if (event->delta < 0)
            {
                radiusUp();
            }
            else
            {
                radiusDown();
            }
        }
        else
        {
            if (event->delta < 0)
            {
                zoomIn();
            }
            else
            {
                zoomOut();
            }
        }
        return true;
    }

    void LensEffect::slotMouseChanged(const QPointF &pos, const QPointF &oldPos,
                                      Qt::MouseButtons buttons, Qt::MouseButtons oldButtons,
                                      Qt::KeyboardModifiers modifiers, Qt::KeyboardModifiers oldModifiers)
    {
        Q_UNUSED(pos)
        Q_UNUSED(oldPos)
        Q_UNUSED(buttons)
        Q_UNUSED(oldButtons)
        Q_UNUSED(modifiers)
        Q_UNUSED(oldModifiers)

        if (isActive() && !m_animating)
        {
            m_animating = true;
            effects->addRepaint(repaintRect());
        }
    }

    void LensEffect::slotWindowAdded(EffectWindow *window)
    {
        connect(window, &EffectWindow::windowDamaged, this, &LensEffect::slotWindowDamaged);
    }

    void LensEffect::slotWindowDamaged()
    {
        if (isActive())
        {
            effects->addRepaint(repaintRect());
        }
    }

    void LensEffect::updateTargetCenter()
    {
        QPointF target = cursorPos();
        m_targetCenter = target;
    }

    void LensEffect::advanceAnimation(double dt)
    {
        updateTargetCenter();

        const double centerFactor = 1.0 - std::exp(-dt * 26.0);
        const double scaleFactor = 1.0 - std::exp(-dt * 18.0);

        m_center += (m_targetCenter - m_center) * centerFactor;
        m_zoom += (m_targetZoom - m_zoom) * scaleFactor;
        m_sourceRadius += (m_targetSourceRadius - m_sourceRadius) * scaleFactor;

        if (QLineF(m_center, m_targetCenter).length() < 0.2)
        {
            m_center = m_targetCenter;
        }
        if (std::abs(m_zoom - m_targetZoom) < 0.001)
        {
            m_zoom = m_targetZoom;
        }
        if (std::abs(m_sourceRadius - m_targetSourceRadius) < 0.05)
        {
            m_sourceRadius = m_targetSourceRadius;
        }

        m_animating = m_center != m_targetCenter || m_zoom != m_targetZoom || m_sourceRadius != m_targetSourceRadius;
    }

    qreal LensEffect::radius() const
    {
        // Pure derivation: the only limits live on the stored source radius
        // (see applyRadius), so Shift+wheel never runs into a clamp that has
        // no visible effect and leaves the stored value in a dead zone.
        return m_sourceRadius * m_zoom;
    }

    RectF LensEffect::lensRect() const
    {
        const qreal r = radius();
        return RectF(m_center.x() - r, m_center.y() - r, r * 2.0, r * 2.0);
    }

    Rect LensEffect::repaintRect() const
    {
        if (!isActive())
        {
            return Rect();
        }
        return lensRect().adjusted(-kShadowMargin, -kShadowMargin, kShadowMargin, kShadowMargin).toAlignedRect();
    }

    bool LensEffect::ensureResources(const RenderViewport &viewport, const QSize &size)
    {
        if (m_texture && m_texture->size() == size)
        {
            return true;
        }

        m_fbo.reset();
        m_texture.reset();

        std::unique_ptr<GLTexture> texture = GLTexture::allocate(GL_RGBA16F, size);
        if (!texture)
        {
            return false;
        }
        texture->setFilter(GL_LINEAR);
        texture->setWrapMode(GL_CLAMP_TO_EDGE);

        auto framebuffer = std::make_unique<GLFramebuffer>(texture.get());
        if (!framebuffer->valid())
        {
            return false;
        }

        m_texture = std::move(texture);
        m_fbo = std::move(framebuffer);

        if (!m_lensShader)
        {
            m_lensShader = ShaderManager::instance()->generateCustomShader(ShaderTrait::MapTexture,
                                                                           kVertexShader, kLensShader);
            if (!m_lensShader)
            {
                return false;
            }
        }
        if (!m_shadowShader)
        {
            m_shadowShader = ShaderManager::instance()->generateCustomShader(ShaderTrait::MapTexture,
                                                                             kVertexShader, kShadowShader);
            if (!m_shadowShader)
            {
                return false;
            }
        }

        Q_UNUSED(viewport)
        return true;
    }

    void LensEffect::prePaintScreen(ScreenPrePaintData &data)
    {
        if (isActive())
        {
            const auto now = std::chrono::steady_clock::now();
            double dt = 1.0 / 60.0;
            if (m_hasLastFrame)
            {
                dt = std::clamp(std::chrono::duration<double>(now - m_lastFrame).count(), 0.0, 0.1);
            }
            m_lastFrame = now;
            m_hasLastFrame = true;

            advanceAnimation(dt);

            const Rect rect = repaintRect();
            if (rect != m_lastRepaintRect)
            {
                effects->addRepaint(m_lastRepaintRect);
                effects->addRepaint(rect);
                m_lastRepaintRect = rect;
            }
            else if (m_animating)
            {
                effects->addRepaint(rect);
            }

            effects->prePaintScreen(data);
            data.paint += rect;
        }
        else
        {
            m_lastRepaintRect = Rect();
            m_hasLastFrame = false;
            effects->prePaintScreen(data);
        }
    }

    void LensEffect::postPaintScreen()
    {
        if (isActive() && m_animating)
        {
            effects->addRepaint(repaintRect());
        }
        effects->postPaintScreen();
    }

    bool LensEffect::paintScreen(const RenderTarget &renderTarget, const RenderViewport &viewport,
                                 int mask, const Region &deviceRegion, LogicalOutput *screen)
    {
        if (!effects->paintScreen(renderTarget, viewport, mask, deviceRegion, screen))
        {
            return false;
        }

        if (!isActive() || !effects->isOpenGLCompositing())
        {
            return true;
        }

        const bool glass = m_style == Style::Glass;
        const bool warp = m_style == Style::Warp;
        // Warp has to know the unmagnified desktop at the rim, so it captures
        // the whole lens; the other styles only capture the source area, which
        // is smaller than the lens by the zoom factor.
        const qreal half = warp ? radius() : m_sourceRadius;
        const RectF lens = lensRect();
        const qreal scale = viewport.scale();

        // Only the part of the capture that is on this screen has pixels. Clip
        // it and grow it up to a fixed texture alignment so that zooming does
        // not reallocate the offscreen texture every frame.
        constexpr int kTextureAlign = 64;
        Rect capture = RectF(m_center.x() - half, m_center.y() - half,
                             half * 2.0, half * 2.0)
                            .toAlignedRect();
        capture &= viewport.renderRect().toAlignedRect();

        QSize blitSize;
        QSize textureSize;
        qreal uvOffsetX = 0.0, uvOffsetY = 0.0, uvScaleX = 0.0, uvScaleY = 0.0;
        qreal uvMinX = 0.0, uvMinY = 0.0, uvMaxX = 1.0, uvMaxY = 1.0;
        if (!capture.isEmpty())
        {
            blitSize = QSize(std::max(1, qRound(capture.width() * scale)),
                             std::max(1, qRound(capture.height() * scale)));
            textureSize = QSize((blitSize.width() + kTextureAlign - 1) / kTextureAlign * kTextureAlign,
                                (blitSize.height() + kTextureAlign - 1) / kTextureAlign * kTextureAlign);

            if (!ensureResources(viewport, textureSize))
            {
                return true;
            }
            if (!m_fbo->blitFromRenderTarget(renderTarget, viewport, capture,
                                             Rect(QPoint(0, 0), blitSize)))
            {
                return true;
            }

            // Texture coordinates for a lens-normalized source offset: the
            // capture may be shifted and smaller than the lens, and the
            // texture may be padded past the blitted area.
            const qreal phiX = qreal(blitSize.width()) / textureSize.width();
            const qreal phiY = qreal(blitSize.height()) / textureSize.height();
            const qreal capW = capture.width();
            const qreal capH = capture.height();
            const qreal dx = capture.x() + capW / 2.0 - m_center.x();
            const qreal dy = capture.y() + capH / 2.0 - m_center.y();
            uvScaleX = phiX * half / capW;
            uvScaleY = phiY * half / capH;
            uvOffsetX = 0.5 * phiX - phiX * dx / capW;
            uvOffsetY = 1.0 - 0.5 * phiY + phiY * dy / capH;

            // Stay on the texel centres of the blitted area so linear filtering
            // never touches the unwritten padding or anything outside the screen.
            const qreal texW = textureSize.width();
            const qreal texH = textureSize.height();
            uvMinX = 0.5 / texW;
            uvMaxX = phiX - 0.5 / texW;
            uvMinY = 1.0 - phiY + 0.5 / texH;
            uvMaxY = 1.0 - 0.5 / texH;
        }

        const QSizeF lensSize(lens.width() * scale, lens.height() * scale);

        GLVertexBuffer *vbo = GLVertexBuffer::streamingBuffer();

        // The offscreen texture stores its content in OpenGL orientation (Y up), so
        // flip the texture coordinates the same way GLTexture::render() does.
        QMatrix4x4 texMatrix;
        texMatrix.translate(0.5f, 0.5f);
        texMatrix.scale(1.0f, -1.0f);
        texMatrix.translate(-0.5f, -0.5f);

        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glActiveTexture(GL_TEXTURE0);

        // Drop shadow.
        if (m_shadowShader && glass)
        {
            ShaderBinder binder(m_shadowShader.get());

            QMatrix4x4 mvp = viewport.projectionMatrix();
            mvp.translate(float((lens.x() - kShadowMargin) * scale),
                          float((lens.y() - kShadowMargin) * scale));
            m_shadowShader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, mvp);
            m_shadowShader->setUniform("uShadowAlpha", 0.35f);
            m_shadowShader->setUniform("uZoom", float(m_zoom));

            const QSizeF shadowSize(lensSize.width() + 2.0 * kShadowMargin * scale,
                                    lensSize.height() + 2.0 * kShadowMargin * scale);
            QMatrix4x4 identity;
            vbo->setVertices(makeQuad(shadowSize, identity));
            vbo->render(GL_TRIANGLE_STRIP);
        }

        // The lens itself.
        if (m_lensShader && !capture.isEmpty())
        {
            ShaderBinder binder(m_lensShader.get());

            QMatrix4x4 mvp = viewport.projectionMatrix();
            mvp.translate(float(lens.x() * scale), float(lens.y() * scale));
            m_lensShader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, mvp);
            m_lensShader->setUniform("sampler", 0);

            const float zoomBoost = float(std::clamp(m_zoom / 2.5, 1.0, 3.0));
            m_lensShader->setUniform("uAberration", glass ? 0.009f * zoomBoost : 0.0f);
            m_lensShader->setUniform("uRimStrength", glass ? 0.20f : 0.0f);
            m_lensShader->setUniform("uRimColor", QVector4D(1.0f, 1.0f, 1.0f, 1.0f));
            m_lensShader->setUniform("uEdgeShade", glass ? 0.10f : 0.0f);
            m_lensShader->setUniform("uWarp", warp ? 1.0f : 0.0f);
            m_lensShader->setUniform("uUvOffset", QVector2D(float(uvOffsetX), float(uvOffsetY)));
            m_lensShader->setUniform("uUvScale", QVector2D(float(uvScaleX), float(uvScaleY)));
            m_lensShader->setUniform("uUvBounds", QVector4D(float(uvMinX), float(uvMinY),
                                                           float(uvMaxX), float(uvMaxY)));
            m_lensShader->setUniform("uZoom", float(m_zoom));

            m_texture->bind();
            vbo->setVertices(makeQuad(lensSize, texMatrix));
            vbo->render(GL_TRIANGLE_STRIP);
            m_texture->unbind();
        }

        return true;
    }

} // namespace KWin

KWIN_EFFECT_FACTORY_SUPPORTED(KWin::LensEffect, "metadata.json",
                              return KWin::effects && KWin::effects->isOpenGLCompositing();)

// The Q_OBJECT inside KWIN_EFFECT_FACTORY is expanded by moc itself, but CMake
// AUTOMOC's scanner does not expand macros and prints a harmless warning about
// this include. The generated file is still needed for Q_PLUGIN_METADATA.
#include "lens.moc"
