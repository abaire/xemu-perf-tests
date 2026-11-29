#ifndef XEMU_PERF_TESTS_LIGHTING_TESTS_H
#define XEMU_PERF_TESTS_LIGHTING_TESTS_H

#include <functional>
#include <string>
#include <vector>

#include "light.h"
#include "test_suite.h"

/**
 * Measures the per-vertex cost of fixed function lighting, with single sided and two sided lighting.
 *
 * Every test draws the same vertex-bound geometry: `load` vertices per frame of tiny triangles, fetched from a compact
 * position + normal vertex array with NV097_DRAW_ARRAYS, so the frame time is dominated by vertex processing rather
 * than by fill or by building the pushbuffer. Culling is disabled and alternate triangles have opposite winding, so
 * half of them are back facing. Their normals point away from the lights, so they are dark with single sided lighting
 * and lit with the (complementary) back colors with two sided lighting.
 *
 * All lights are point (local) lights with specular enabled. Each light has an effectively infinite range and no
 * attenuation, so every light contributes to every vertex.
 *
 * The AllLights tests enable all 8 hardware lights and are the calibrated benchmarks. The Sweep tests show how the cost
 * scales with the number of lights. They are excluded from calibration and all run at the same load, the AllLights-
 * TwoSided load unless overridden, so their busy times can be compared directly. At low light counts the frame time
 * may be bound by vertex fetch or triangle setup rather than by lighting, so a flat start to the sweep does not by
 * itself mean the per-light cost is nonlinear.
 */
class LightingTests : public TestSuite {
 public:
  LightingTests(TestHost &host, std::string output_dir, const Config &config);

  void Initialize() override;
  void Deinitialize() override;

 private:
  //! Packed vertex fetched by the GPU.
  struct LitVertex {
    float position[3];
    float normal[3];
  };

  //! Draws a frame with the given lighting state at `num_vertices` vertices and reports results under `test_name`.
  //! If `lit` is false, lighting is disabled and `num_lights` and `two_sided` are ignored.
  void Test(const std::string &test_name, bool lit, uint32_t num_lights, bool two_sided, uint32_t num_vertices);

  //! Sets up the lighting registers. Must be called after the modelview matrix is set, since light positions are
  //! transformed by it.
  void SetupLighting(bool lit, uint32_t num_lights, bool two_sided);

  //! Pushes `num_vertices` vertices of triangles, cycling through the vertex buffer.
  static void DrawVertices(uint32_t num_vertices);

  //! Points the vertex attribute arrays at the vertex buffer and disables all others.
  void BindVertexArrays() const;

  //! Disables all vertex attribute arrays.
  static void ClearVertexArrays();

  LitVertex *vertex_buffer_{nullptr};

  std::vector<PBKitPlusPlus::PointLight> lights_;

  static constexpr const char *kSuiteName = "Lighting";
};

#endif  // XEMU_PERF_TESTS_LIGHTING_TESTS_H
