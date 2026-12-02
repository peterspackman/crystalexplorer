#include "frameworkrenderer.h"
#include "drawingstyle.h"
#include "graphics.h"
#include "scene_export_data.h"
#include "settings.h"
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QScopeGuard>
#include <algorithm>
#include <tuple>

namespace cx::graphics {

FrameworkRenderer::FrameworkRenderer(ChemicalStructure *structure,
                                     QObject *parent)
    : QObject(parent) {
  m_interactionComponentColors = {
      {"coulomb", QColor("#a40000")},
      {"polarization", QColor("#b86092")},
      {"exchange", QColor("#721b3e")},
      {"repulsion", QColor("#ffcd12")},
      {"dispersion", QColor("#007e2f")},
      {"total", QColor("#16317d")},
      {"crystal total", QColor("#16317d")},
      {"solvation total", QColor("#16317d")},
      {"solvation (a->b)", QColor("#008b8b")},
      {"solvation (b->a)", QColor("#20b2aa")},
      {"crystal (redistributed)", QColor("#1e90ff")}};

  m_defaultInteractionComponentColor = QColor("#00b7a7");

  update(structure);
}

void FrameworkRenderer::update(ChemicalStructure *structure) {
  m_structure = structure;
  if (m_structure)
    m_interactions = structure->pairInteractions();
  m_needsUpdate = true;
}

float FrameworkRenderer::thickness() const { return m_options.scale; }
void FrameworkRenderer::setThickness(float t) { m_options.scale = t; }

void FrameworkRenderer::setOptions(const FrameworkOptions &o) {
  m_needsUpdate = true;
  m_options = o;
}

void FrameworkRenderer::updateRendererUniforms(
    const RendererUniforms &uniforms) {
  m_uniforms = uniforms;
}

void FrameworkRenderer::updateInteractions() { m_needsUpdate = true; }
void FrameworkRenderer::forceUpdates() { m_needsUpdate = true; }

void FrameworkRenderer::setModel(const QString &model) {
  m_options.model = model;
}

void FrameworkRenderer::setComponent(const QString &comp) {
  m_options.component = comp;
}

std::pair<QVector3D, QVector3D>
FrameworkRenderer::getPairPositions(const FragmentDimer &pair) const {
  occ::Vec3 pa, pb;
  switch (m_options.connectionMode) {
  case FrameworkOptions::ConnectionMode::CentersOfMass:
    pa = pair.a.centerOfMass();
    pb = pair.b.centerOfMass();
    break;
  case FrameworkOptions::ConnectionMode::NearestAtoms:
    pa = pair.a.positions.col(pair.nearestAtomIndexA);
    pb = pair.b.positions.col(pair.nearestAtomIndexB);
    break;
  default:
    pa = pair.a.centroid();
    pb = pair.b.centroid();
    break;
  }
  return {QVector3D(pa.x(), pa.y(), pa.z()), QVector3D(pb.x(), pb.y(), pb.z())};
}

void FrameworkRenderer::handleInteractionsUpdate() {
  if (!m_needsUpdate)
    return;
  m_labels.beginUpdates();
  m_labels.clear();
  size_t layerCount = 0;
  const auto finishUpdates = qScopeGuard([this, &layerCount]() {
    m_layers.resize(layerCount);
    m_labels.endUpdates();
    m_needsUpdate = false;
  });

  if (!m_structure || !m_interactions ||
      m_options.display == FrameworkOptions::Display::None)
    return;

  // Check impostor setting once per update for performance
  bool useImpostors =
      settings::readSetting(settings::keys::USE_IMPOSTOR_RENDERING).toBool();

  FragmentPairSettings pairSettings;

  pairSettings.allowInversion =
      m_options.allowInversion &
      m_interactions->hasPermutationSymmetry(m_options.model);

  // Safety check: ensure structure has completed fragments before finding pairs
  if (m_structure->numberOfAtoms() == 0) {
    return;
  }

  auto fragmentPairs = m_structure->findFragmentPairs(pairSettings);

  std::vector<FragmentDimer> uniquePairs = fragmentPairs.uniquePairs;

  // Safety check: ensure we have valid fragment pairs
  if (uniquePairs.empty()) {
    return;
  }

  auto interactionMap =
      m_interactions->getInteractionsMatchingFragments(uniquePairs);

  auto uniqueInteractions = interactionMap.value(m_options.model, {});
  if (uniqueInteractions.empty() ||
      uniqueInteractions.size() < uniquePairs.size())
    return;

  const auto components = m_options.activeComponents();
  for (const auto &layer : components) {
    if (layer.opacity <= 0.0f)
      continue;
    if (layerCount == m_layers.size())
      m_layers.push_back(std::make_unique<LayerRenderers>());
    auto &renderers = *m_layers[layerCount++];
    renderers.opacity = layer.opacity;
    const auto geometry = std::tie(renderers.lines, renderers.ellipsoids,
                                   renderers.cylinders, renderers.sphereImpostors,
                                   renderers.cylinderImpostors);
    std::apply([](auto &...renderer) { (renderer.beginUpdates(), ...); }, geometry);
    std::apply([](auto &...renderer) { (renderer.clear(), ...); }, geometry);
    const auto finishLayer = qScopeGuard([&geometry]() {
      std::apply([](auto &...renderer) { (renderer.endUpdates(), ...); }, geometry);
    });

    QColor color = m_options.customColor;
    if (m_options.coloring == FrameworkOptions::Coloring::Component) {
      color = m_interactionComponentColors.value(
          layer.name.toLower(), m_defaultInteractionComponentColor);
    }

    std::vector<std::tuple<QColor, double, QString>> energies;
    energies.reserve(uniqueInteractions.size());

    double emin = std::numeric_limits<double>::max();
    double emax = std::numeric_limits<double>::min();

    for (const auto *interaction : uniqueInteractions) {
      QColor c = color;
      double energy = 0.0;
      QString label = "";
      if (interaction) {
        energy = interaction->getComponent(layer.name);
        if (m_options.coloring == FrameworkOptions::Coloring::Interaction) {
          c = interaction->color();
        }
        switch (m_options.labels) {
        case FrameworkOptions::LabelDisplay::Value:
          label = QString::number(energy, 'd', 1);
          break;
        case FrameworkOptions::LabelDisplay::Interaction: {
          const auto &params = interaction->parameters();
          label = interaction->label();
          break;
        }
        case FrameworkOptions::LabelDisplay::Fragments: {
          const auto &params = interaction->parameters();
          label = m_structure->getFragmentLabel(
                      params.fragmentDimer.a.asymmetricFragmentIndex) +
                  ":" +
                  m_structure->getFragmentLabel(
                      params.fragmentDimer.b.asymmetricFragmentIndex);
          break;
        }
        default:
          break;
        }
      }
      if (components.size() > 1 && !label.isEmpty())
        label = layer.name + ": " + label;
      emin = qMin(energy, emin);
      emax = qMax(energy, emax);
      energies.push_back({c, energy, label});
    }

    if (m_options.coloring == FrameworkOptions::Coloring::Value) {
      // Blue (binding/negative) to White (neutral) to Orange (repulsive/positive)
      // For tricolor map, ensure range spans from negative to positive
      double minVal = qMin(emin, 0.0);
      double maxVal = qMax(emax, 0.0);
      ColorMap cmap("OrangeWhiteBlue", minVal, maxVal);
      for (auto &[color, energy, label] : energies) {
        color = cmap(energy);
      }
    }

    const bool inv = pairSettings.allowInversion;

    const auto selectedFragments = m_structure->selectedFragments();
    ankerl::unordered_dense::set<FragmentIndex, FragmentIndexHash> selected(
        selectedFragments.begin(), selectedFragments.end());

    for (const auto &[fragIndex, molPairs] : fragmentPairs.pairs) {
      for (const auto &[pair, uniqueIndex] : molPairs) {
        if (selected.size() != 0) {
          if (m_options.showOnlySelectedFragmentInteractions &&
              selected.size() > 1) {
            if (selected.find(pair.index.a) == selected.end() ||
                selected.find(pair.index.b) == selected.end())
              continue;
          } else {
            if (selected.find(pair.index.a) == selected.end() &&
                selected.find(pair.index.b) == selected.end())
              continue;
          }
        }
        auto [color, energy, label] = energies[uniqueIndex];
        if ((layer.cutoff != 0.0) && (std::abs(energy) <= layer.cutoff))
          continue;
        double scale = -energy * thickness();
        if (std::abs(scale) < 1e-4)
          continue;

        auto [va, vb] = getPairPositions(pair);
        QVector3D m = va + (vb - va) * 0.5;

        const double lineWidth = DrawingStyleConstants::bondLineWidth;

        if (inv) {
          if (pair.index.b > pair.index.a)
            continue;
          if (m_options.display == FrameworkOptions::Display::Tubes) {
            if (useImpostors) {
              // Use impostor renderers
              cx::graphics::addSphereToSphereRenderer(&renderers.sphereImpostors,
                                                      va, color, std::abs(scale));
              cx::graphics::addSphereToSphereRenderer(&renderers.sphereImpostors,
                                                      vb, color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(
                  &renderers.cylinderImpostors, va, vb, color, color, scale);
            } else {
              // Use geometry-based renderers
              cx::graphics::addSphereToEllipsoidRenderer(&renderers.ellipsoids, va,
                                                         color, std::abs(scale));
              cx::graphics::addSphereToEllipsoidRenderer(&renderers.ellipsoids, vb,
                                                         color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(
                  &renderers.cylinders, va, vb, color, color, scale);
            }
          } else if (m_options.display == FrameworkOptions::Display::Lines) {
            cx::graphics::addLineToLineRenderer(renderers.lines, va, vb,
                                                lineWidth, color);
          }
          if (!label.isEmpty())
            cx::graphics::addTextToBillboardRenderer(m_labels, m, label);
        } else {
          QVector3D m2 = va + (m - va) * 0.5;
          if (m_options.display == FrameworkOptions::Display::Tubes) {
            if (useImpostors) {
              // Use impostor renderers
              cx::graphics::addSphereToSphereRenderer(&renderers.sphereImpostors,
                                                      va, color, std::abs(scale));
              cx::graphics::addSphereToSphereRenderer(&renderers.sphereImpostors, m,
                                                      color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(
                  &renderers.cylinderImpostors, va, m, color, color, scale);
            } else {
              // Use geometry-based renderers
              cx::graphics::addSphereToEllipsoidRenderer(&renderers.ellipsoids, va,
                                                         color, std::abs(scale));
              cx::graphics::addSphereToEllipsoidRenderer(&renderers.ellipsoids, m,
                                                         color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(&renderers.cylinders, va,
                                                          m, color, color, scale);
            }
          } else if (m_options.display == FrameworkOptions::Display::Lines) {
            cx::graphics::addLineToLineRenderer(renderers.lines, va, m, lineWidth,
                                                color);
          }
          if (!label.isEmpty())
            cx::graphics::addTextToBillboardRenderer(m_labels, m2, label);
        }
      }
    }
  }
}

void FrameworkRenderer::draw(bool forPicking) {
  if (forPicking)
    return;
  if (m_needsUpdate)
    handleInteractionsUpdate();

  const bool useImpostors =
      settings::readSetting(settings::keys::USE_IMPOSTOR_RENDERING).toBool();
  auto drawLayer = [this, useImpostors](LayerRenderers &layer) {
    auto draw = [this, &layer](auto &renderer) {
      renderer.bind();
      m_uniforms.apply(&renderer);
      renderer.program()->setUniformValue("u_frameworkOpacity", layer.opacity);
      renderer.draw();
      renderer.release();
    };
    if (m_options.display == FrameworkOptions::Display::Lines) {
      draw(layer.lines);
    } else if (useImpostors) {
      draw(layer.sphereImpostors);
      draw(layer.cylinderImpostors);
    } else {
      draw(layer.ellipsoids);
      draw(layer.cylinders);
    }
  };

  for (const auto &layer : m_layers) {
    if (layer->opacity >= 1.0f)
      drawLayer(*layer);
  }

  if (std::any_of(m_layers.begin(), m_layers.end(),
                  [](const auto &layer) { return layer->opacity < 1.0f; })) {
    auto *gl = QOpenGLContext::currentContext()->functions();
    GLboolean depthWrite = GL_TRUE;
    gl->glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    GLint depthFunc = GL_GREATER;
    gl->glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    gl->glDepthMask(GL_FALSE);
    gl->glDepthFunc(GL_GEQUAL);
    for (const auto &layer : m_layers) {
      if (layer->opacity < 1.0f)
        drawLayer(*layer);
    }
    gl->glDepthFunc(depthFunc);
    gl->glDepthMask(depthWrite);
  }

  m_labels.bind();
  m_uniforms.apply(&m_labels);
  m_labels.draw();
  m_labels.release();
}

std::vector<FrameworkRenderer::FrameworkTube>
FrameworkRenderer::generateFrameworkTubes() const {
  std::vector<FrameworkTube> tubes;

  if (!m_structure || !m_interactions) {
    return tubes;
  }

  if (m_options.display == FrameworkOptions::Display::None) {
    return tubes;
  }

  FragmentPairSettings pairSettings;
  pairSettings.allowInversion =
      m_options.allowInversion &
      m_interactions->hasPermutationSymmetry(m_options.model);

  // Safety check: ensure structure has completed fragments before finding pairs
  if (m_structure->numberOfAtoms() == 0) {
    return tubes;
  }

  auto fragmentPairs = m_structure->findFragmentPairs(pairSettings);
  std::vector<FragmentDimer> uniquePairs = fragmentPairs.uniquePairs;

  // Safety check: ensure we have valid fragment pairs
  if (uniquePairs.empty()) {
    return tubes;
  }

  auto interactionMap =
      m_interactions->getInteractionsMatchingFragments(uniquePairs);

  auto uniqueInteractions = interactionMap.value(m_options.model, {});
  if (uniqueInteractions.empty() ||
      uniqueInteractions.size() < uniquePairs.size())
    return tubes;

  const auto components = m_options.activeComponents();
  for (const auto &layer : components) {
    if (layer.opacity <= 0.0f)
      continue;
    QColor color = m_options.customColor;
    if (m_options.coloring == FrameworkOptions::Coloring::Component) {
      color = m_interactionComponentColors.value(
          layer.name.toLower(), m_defaultInteractionComponentColor);
    }

    std::vector<std::tuple<QColor, double, QString>> energies;
    energies.reserve(uniqueInteractions.size());

    double emin = std::numeric_limits<double>::max();
    double emax = std::numeric_limits<double>::min();

    for (const auto *interaction : uniqueInteractions) {
      QColor c = color;
      double energy = 0.0;
      QString label = "";
      if (interaction) {
        energy = interaction->getComponent(layer.name);
        if (m_options.coloring == FrameworkOptions::Coloring::Interaction) {
          c = interaction->color();
        }
        switch (m_options.labels) {
        case FrameworkOptions::LabelDisplay::Value:
          label = QString::number(energy, 'd', 1);
          break;
        case FrameworkOptions::LabelDisplay::Interaction: {
          label = interaction->label();
          break;
        }
        case FrameworkOptions::LabelDisplay::Fragments: {
          const auto &params = interaction->parameters();
          label = m_structure->getFragmentLabel(
                      params.fragmentDimer.a.asymmetricFragmentIndex) +
                  ":" +
                  m_structure->getFragmentLabel(
                      params.fragmentDimer.b.asymmetricFragmentIndex);
          break;
        }
        default:
          break;
        }
      }
      if (components.size() > 1)
        label = label.isEmpty() ? layer.name : layer.name + ": " + label;
      emin = qMin(energy, emin);
      emax = qMax(energy, emax);
      energies.push_back({c, energy, label});
    }

    if (m_options.coloring == FrameworkOptions::Coloring::Value) {
      // Blue (binding/negative) to White (neutral) to Orange (repulsive/positive)
      // For tricolor map, ensure range spans from negative to positive
      double minVal = qMin(emin, 0.0);
      double maxVal = qMax(emax, 0.0);
      ColorMap cmap("OrangeWhiteBlue", minVal, maxVal);
      for (auto &[color, energy, label] : energies) {
        color = cmap(energy);
      }
    }

    const bool inv = pairSettings.allowInversion;
    const auto selectedFragments = m_structure->selectedFragments();
    ankerl::unordered_dense::set<FragmentIndex, FragmentIndexHash> selected(
        selectedFragments.begin(), selectedFragments.end());

    for (const auto &[fragIndex, molPairs] : fragmentPairs.pairs) {
      for (const auto &[pair, uniqueIndex] : molPairs) {
        if (selected.size() != 0) {
          if (m_options.showOnlySelectedFragmentInteractions &&
              selected.size() > 1) {
            if (selected.find(pair.index.a) == selected.end() ||
                selected.find(pair.index.b) == selected.end())
              continue;
          } else {
            if (selected.find(pair.index.a) == selected.end() &&
                selected.find(pair.index.b) == selected.end())
              continue;
          }
        }
        auto [tubeColor, energy, label] = energies[uniqueIndex];
        tubeColor.setAlphaF(layer.opacity);
        if ((layer.cutoff != 0.0) && (std::abs(energy) <= layer.cutoff))
          continue;
        double scale = -energy * thickness();
        if (std::abs(scale) < 1e-4)
          continue;

        auto [va, vb] = getPairPositions(pair);

        if (m_options.display == FrameworkOptions::Display::Tubes) {
          if (inv) {
            // Full tube from va to vb
            FrameworkTube tube;
            tube.startPos = va;
            tube.endPos = vb;
            tube.color = tubeColor;
            tube.radius = std::abs(scale);
            tube.label = label;
            tubes.push_back(tube);
          } else {
            // Two half-tubes
            QVector3D m = va + (vb - va) * 0.5;

            FrameworkTube tubeA;
            tubeA.startPos = va;
            tubeA.endPos = m;
            tubeA.color = tubeColor;
            tubeA.radius = std::abs(scale);
            tubeA.label = label + "_A";
            tubes.push_back(tubeA);

            FrameworkTube tubeB;
            tubeB.startPos = m;
            tubeB.endPos = vb;
            tubeB.color = tubeColor;
            tubeB.radius = std::abs(scale);
            tubeB.label = label + "_B";
            tubes.push_back(tubeB);
          }
        }
        // Note: We could extend this to handle Display::Lines mode by creating
        // thin tubes
      }
    }
  }

  return tubes;
}

void FrameworkRenderer::getCurrentFrameworkForExport(
    SceneExportData &data) const {
  auto tubes = generateFrameworkTubes();

  qDebug() << "Framework export: Generated" << tubes.size()
           << "framework tubes";

  for (const auto &tube : tubes) {
    // Add cylinder
    ExportCylinder cylinder;
    cylinder.startPosition = tube.startPos;
    cylinder.endPosition = tube.endPos;
    cylinder.radius = tube.radius;
    cylinder.color = tube.color;
    cylinder.name = "Framework-" + tube.label;
    cylinder.group = "Framework";
    data.cylinders().push_back(cylinder);

    // Add sphere caps at both ends
    ExportSphere sphereA;
    sphereA.position = tube.startPos;
    sphereA.radius = tube.radius;
    sphereA.color = tube.color;
    sphereA.name = "Framework-" + tube.label + "-CapA";
    sphereA.group = "Framework";
    data.spheres().push_back(sphereA);

    ExportSphere sphereB;
    sphereB.position = tube.endPos;
    sphereB.radius = tube.radius;
    sphereB.color = tube.color;
    sphereB.name = "Framework-" + tube.label + "-CapB";
    sphereB.group = "Framework";
    data.spheres().push_back(sphereB);
  }
}

} // namespace cx::graphics
