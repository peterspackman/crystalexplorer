#include "frameworkrenderer.h"
#include "drawingstyle.h"
#include "graphics.h"
#include "scene_export_data.h"
#include "settings.h"
#include <QElapsedTimer>
#include <QScopeGuard>

namespace cx::graphics {

FrameworkRenderer::FrameworkRenderer(ChemicalStructure *structure,
                                     QObject *parent)
    : QObject(parent) {
  m_ellipsoidRenderer = new EllipsoidRenderer();
  m_cylinderRenderer = new CylinderRenderer();
  m_sphereImpostorRenderer = new SphereImpostorRenderer();
  m_cylinderImpostorRenderer = new CylinderImpostorRenderer();
  m_lineRenderer = new LineRenderer();
  m_labelRenderer = new BillboardRenderer();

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

void FrameworkRenderer::beginUpdates() {
  // Always clear all renderers to ensure clean state when switching modes
  m_lineRenderer->beginUpdates();
  m_ellipsoidRenderer->beginUpdates();
  m_cylinderRenderer->beginUpdates();
  m_sphereImpostorRenderer->beginUpdates();
  m_cylinderImpostorRenderer->beginUpdates();
  m_labelRenderer->beginUpdates();
}

void FrameworkRenderer::endUpdates() {
  m_lineRenderer->endUpdates();
  m_ellipsoidRenderer->endUpdates();
  m_cylinderRenderer->endUpdates();
  m_sphereImpostorRenderer->endUpdates();
  m_cylinderImpostorRenderer->endUpdates();
  m_labelRenderer->endUpdates();
}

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
  beginUpdates();
  const auto finishUpdates = qScopeGuard([this]() {
    endUpdates();
    m_needsUpdate = false;
  });
  m_ellipsoidRenderer->clear();
  m_lineRenderer->clear();
  m_cylinderRenderer->clear();
  m_sphereImpostorRenderer->clear();
  m_cylinderImpostorRenderer->clear();
  m_labelRenderer->clear();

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
              cx::graphics::addSphereToSphereRenderer(m_sphereImpostorRenderer,
                                                      va, color, std::abs(scale));
              cx::graphics::addSphereToSphereRenderer(m_sphereImpostorRenderer,
                                                      vb, color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(
                  m_cylinderImpostorRenderer, va, vb, color, color, scale);
            } else {
              // Use geometry-based renderers
              cx::graphics::addSphereToEllipsoidRenderer(m_ellipsoidRenderer, va,
                                                         color, std::abs(scale));
              cx::graphics::addSphereToEllipsoidRenderer(m_ellipsoidRenderer, vb,
                                                         color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(
                  m_cylinderRenderer, va, vb, color, color, scale);
            }
          } else if (m_options.display == FrameworkOptions::Display::Lines) {
            cx::graphics::addLineToLineRenderer(*m_lineRenderer, va, vb,
                                                lineWidth, color);
          }
          if (!label.isEmpty())
            cx::graphics::addTextToBillboardRenderer(*m_labelRenderer, m, label);
        } else {
          QVector3D m2 = va + (m - va) * 0.5;
          if (m_options.display == FrameworkOptions::Display::Tubes) {
            if (useImpostors) {
              // Use impostor renderers
              cx::graphics::addSphereToSphereRenderer(m_sphereImpostorRenderer,
                                                      va, color, std::abs(scale));
              cx::graphics::addSphereToSphereRenderer(m_sphereImpostorRenderer, m,
                                                      color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(
                  m_cylinderImpostorRenderer, va, m, color, color, scale);
            } else {
              // Use geometry-based renderers
              cx::graphics::addSphereToEllipsoidRenderer(m_ellipsoidRenderer, va,
                                                         color, std::abs(scale));
              cx::graphics::addSphereToEllipsoidRenderer(m_ellipsoidRenderer, m,
                                                         color, std::abs(scale));
              cx::graphics::addCylinderToCylinderRenderer(m_cylinderRenderer, va,
                                                          m, color, color, scale);
            }
          } else if (m_options.display == FrameworkOptions::Display::Lines) {
            cx::graphics::addLineToLineRenderer(*m_lineRenderer, va, m, lineWidth,
                                                color);
          }
          if (!label.isEmpty())
            cx::graphics::addTextToBillboardRenderer(*m_labelRenderer, m2, label);
        }
      }
    }
  }
}

void FrameworkRenderer::draw(bool forPicking) {
  if (m_needsUpdate) {
    handleInteractionsUpdate();
  }

  const auto storedRenderMode = m_uniforms.u_renderMode;

  // Only draw based on the framework display mode
  if (m_options.display == FrameworkOptions::Display::Tubes) {
    // Check if impostor rendering is enabled for tubes mode
    bool useImpostors =
        settings::readSetting(settings::keys::USE_IMPOSTOR_RENDERING).toBool();

    if (useImpostors) {
      // Use impostor renderers for better performance
      m_sphereImpostorRenderer->bind();
      m_uniforms.apply(m_sphereImpostorRenderer);
      m_sphereImpostorRenderer->draw();
      m_sphereImpostorRenderer->release();

      m_cylinderImpostorRenderer->bind();
      m_uniforms.apply(m_cylinderImpostorRenderer);
      m_cylinderImpostorRenderer->draw();
      m_cylinderImpostorRenderer->release();
    } else {
      // Use geometry-based renderers
      m_ellipsoidRenderer->bind();
      m_uniforms.apply(m_ellipsoidRenderer);
      m_ellipsoidRenderer->draw();
      m_ellipsoidRenderer->release();

      m_cylinderRenderer->bind();
      m_uniforms.apply(m_cylinderRenderer);
      m_cylinderRenderer->draw();
      m_cylinderRenderer->release();
    }
  } else if (m_options.display == FrameworkOptions::Display::Lines) {
    // Only draw lines for lines mode
    m_lineRenderer->bind();
    m_uniforms.apply(m_lineRenderer);
    m_lineRenderer->draw();
    m_lineRenderer->release();
  }
  // For FrameworkOptions::Display::None, draw nothing

  // Always draw labels if they exist
  m_labelRenderer->bind();
  m_uniforms.apply(m_labelRenderer);
  m_labelRenderer->draw();
  m_labelRenderer->release();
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
