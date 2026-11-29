#include "lighting_tests.h"

#include <pbkit/pbkit.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmacro-redefined"
#include <windows.h>
#pragma clang diagnostic pop

#include <algorithm>
#include <cmath>

#include "debug_output.h"
#include "nxdk_ext.h"
#include "pushbuffer.h"
#include "test_host.h"

using namespace PBKitPlusPlus;
using namespace XboxMath;

static constexpr char kAllLightsOneSidedTest[] = "AllLights-OneSided";
static constexpr char kAllLightsTwoSidedTest[] = "AllLights-TwoSided";
static constexpr char kSweepUnlitTest[] = "Sweep-Unlit";
static constexpr char kSweepOneSidedPrefix[] = "Sweep-OneSided-";
static constexpr char kSweepTwoSidedPrefix[] = "Sweep-TwoSided-";

static constexpr uint32_t kIterations = 10;

static constexpr uint32_t kMaxLights = 8;

// Placeholder load (vertices per frame), used only for tests that have no entry in the calibration baseline and no
// runtime config override. This is not calibrated.
static constexpr uint32_t kDefaultVertices = 30000;

// Maximum number of vertices in a single NV097_DRAW_ARRAYS method, rounded down to whole triangles.
static constexpr uint32_t kVerticesPerDrawArrays = 255;

// Number of vertices in the vertex buffer. A whole number of NV097_DRAW_ARRAYS methods, and small enough that every
// start index fits in NV097_DRAW_ARRAYS_START_INDEX.
static constexpr uint32_t kBufferVertices = kVerticesPerDrawArrays * 256;

// Size of the grid cell in which each tiny triangle is drawn. Large enough that the vertex buffer has at least one
// triangle per cell, so a full pass over the buffer covers the whole screen.
static constexpr uint32_t kCellSize = 4;

// Distance of the lights in front of the geometry, which is drawn at z = 0 and faces -z.
static constexpr float kLightZ = -200.f;

// Effectively infinite range, so every light affects every vertex.
static constexpr float kLightRange = 1e30f;

//! Returns the load rounded down to a whole number of triangles.
static uint32_t TriangleVertices(uint32_t load) { return load - (load % 3); }

static std::string SweepTestName(bool two_sided, uint32_t num_lights) {
  return std::string(two_sided ? kSweepTwoSidedPrefix : kSweepOneSidedPrefix) + std::to_string(num_lights);
}

/**
 * Initializes the test suite and creates test cases.
 *
 * @tc AllLights-OneSided
 *  Draws `load` vertices with all 8 point lights enabled and single sided lighting.
 *
 * @tc AllLights-TwoSided
 *  Draws `load` vertices with all 8 point lights enabled and two sided lighting, so both front and back colors are
 *  computed for every vertex.
 *
 * @tc Sweep-Unlit
 *  Draws the sweep load of vertices with lighting disabled. Baseline for the cost of the geometry alone.
 *
 * @tc Sweep-OneSided-0
 *  Draws the sweep load of vertices with lighting enabled but no lights, so only the scene ambient and emission
 *  terms are computed, with single sided lighting. Shows the fixed cost of enabling lighting.
 *
 * @tc Sweep-OneSided-1
 *  Draws the sweep load of vertices with 1 point light enabled and single sided lighting.
 *
 * @tc Sweep-OneSided-2
 *  Draws the sweep load of vertices with 2 point lights enabled and single sided lighting.
 *
 * @tc Sweep-OneSided-3
 *  Draws the sweep load of vertices with 3 point lights enabled and single sided lighting.
 *
 * @tc Sweep-OneSided-4
 *  Draws the sweep load of vertices with 4 point lights enabled and single sided lighting.
 *
 * @tc Sweep-OneSided-5
 *  Draws the sweep load of vertices with 5 point lights enabled and single sided lighting.
 *
 * @tc Sweep-OneSided-6
 *  Draws the sweep load of vertices with 6 point lights enabled and single sided lighting.
 *
 * @tc Sweep-OneSided-7
 *  Draws the sweep load of vertices with 7 point lights enabled and single sided lighting.
 *
 * @tc Sweep-OneSided-8
 *  Draws the sweep load of vertices with 8 point lights enabled and single sided lighting.
 *
 * @tc Sweep-TwoSided-0
 *  As Sweep-OneSided-0, with two sided lighting.
 *
 * @tc Sweep-TwoSided-1
 *  Draws the sweep load of vertices with 1 point light enabled and two sided lighting.
 *
 * @tc Sweep-TwoSided-2
 *  Draws the sweep load of vertices with 2 point lights enabled and two sided lighting.
 *
 * @tc Sweep-TwoSided-3
 *  Draws the sweep load of vertices with 3 point lights enabled and two sided lighting.
 *
 * @tc Sweep-TwoSided-4
 *  Draws the sweep load of vertices with 4 point lights enabled and two sided lighting.
 *
 * @tc Sweep-TwoSided-5
 *  Draws the sweep load of vertices with 5 point lights enabled and two sided lighting.
 *
 * @tc Sweep-TwoSided-6
 *  Draws the sweep load of vertices with 6 point lights enabled and two sided lighting.
 *
 * @tc Sweep-TwoSided-7
 *  Draws the sweep load of vertices with 7 point lights enabled and two sided lighting.
 *
 * @tc Sweep-TwoSided-8
 *  Draws the sweep load of vertices with 8 point lights enabled and two sided lighting.
 *
 * The sweep load is the Sweep test's own load if one is set, otherwise the AllLights-TwoSided load, so that every
 * point of the sweep fits in a frame wherever AllLights-TwoSided does.
 */
LightingTests::LightingTests(TestHost &host, std::string output_dir, const Config &config)
    : TestSuite(host, std::move(output_dir), kSuiteName, config) {
  tests_[kAllLightsOneSidedTest] = [this]() {
    Test(kAllLightsOneSidedTest, true, kMaxLights, false,
         TriangleVertices(GetLoad(kAllLightsOneSidedTest, kDefaultVertices)));
  };
  tests_[kAllLightsTwoSidedTest] = [this]() {
    Test(kAllLightsTwoSidedTest, true, kMaxLights, true,
         TriangleVertices(GetLoad(kAllLightsTwoSidedTest, kDefaultVertices)));
  };

  // The sweep tests are compared with each other at equal loads, so calibrating each to the frame budget would defeat
  // them. Each looks up its own load so that its results are annotated with the load it ran at.
  auto add_sweep = [this](const std::string &name, bool lit, uint32_t num_lights, bool two_sided) {
    tests_[name] = [this, name, lit, num_lights, two_sided]() {
      const uint32_t sweep_load = GetLoad(kAllLightsTwoSidedTest, kDefaultVertices);
      Test(name, lit, num_lights, two_sided, TriangleVertices(GetLoad(name, sweep_load)));
    };
    uncalibrated_tests_.insert(name);
  };

  add_sweep(kSweepUnlitTest, false, 0, false);
  for (auto two_sided : {false, true}) {
    for (uint32_t num_lights = 0; num_lights <= kMaxLights; ++num_lights) {
      add_sweep(SweepTestName(two_sided, num_lights), true, num_lights, two_sided);
    }
  }
}

void LightingTests::Initialize() {
  TestSuite::Initialize();

  if (!vertex_buffer_) {
    vertex_buffer_ = static_cast<LitVertex *>(MmAllocateContiguousMemoryEx(
        sizeof(LitVertex) * kBufferVertices, 0, MAXRAM, 0, PAGE_WRITECOMBINE | PAGE_READWRITE));
    ASSERT(vertex_buffer_ && "Failed to allocate vertex buffer");
  }

  // Tiny triangles in a grid of cells covering the screen. Odd triangles are wound the other way, so with culling
  // disabled half are back facing. Normals are tilted by varying amounts so that the lighting varies across the screen.
  // Back facing triangles have normals pointing away from the lights, so single sided lighting leaves them dark, while
  // two sided lighting, which lights back faces with the reversed normal, lights them with the back colors.
  const uint32_t columns = host_.GetFramebufferWidth() / kCellSize;
  const uint32_t rows = host_.GetFramebufferHeight() / kCellSize;
  const auto size = static_cast<float>(kCellSize - 1);
  for (uint32_t triangle = 0; triangle < kBufferVertices / 3; ++triangle) {
    const uint32_t cell = triangle % (columns * rows);
    const auto left = static_cast<float>((cell % columns) * kCellSize);
    const auto top = static_cast<float>((cell / columns) * kCellSize);

    float nx = static_cast<float>(static_cast<int>((cell % columns) * 15 / columns) - 7) * 0.1f;
    float ny = static_cast<float>(static_cast<int>((cell / columns) * 15 / rows) - 7) * 0.1f;
    float nz = -1.f;
    const float inv_length = 1.f / sqrtf(nx * nx + ny * ny + nz * nz);
    nx *= inv_length;
    ny *= inv_length;
    nz *= inv_length;

    const float corners[3][2] = {{left, top}, {left + size, top}, {left, top + size}};
    static constexpr uint32_t kFrontOrder[3] = {0, 1, 2};
    static constexpr uint32_t kBackOrder[3] = {0, 2, 1};
    const bool back_facing = (triangle & 1) != 0;
    const uint32_t *order = back_facing ? kBackOrder : kFrontOrder;
    const float normal_sign = back_facing ? -1.f : 1.f;

    LitVertex *vertex = vertex_buffer_ + triangle * 3;
    for (uint32_t i = 0; i < 3; ++i, ++vertex) {
      vertex->position[0] = corners[order[i]][0];
      vertex->position[1] = corners[order[i]][1];
      vertex->position[2] = 0.f;
      vertex->normal[0] = nx * normal_sign;
      vertex->normal[1] = ny * normal_sign;
      vertex->normal[2] = nz * normal_sign;
    }
  }

  // Point lights on a ring in front of the screen, each a different color. Colors are scaled so that the sum of all 8
  // does not saturate.
  static constexpr float kFrontColors[kMaxLights][3] = {
      {1.f, 0.2f, 0.2f}, {0.2f, 1.f, 0.2f}, {0.2f, 0.2f, 1.f}, {1.f, 1.f, 0.2f},
      {1.f, 0.2f, 1.f},  {0.2f, 1.f, 1.f},  {1.f, 0.6f, 0.2f}, {0.6f, 0.2f, 1.f},
  };
  static constexpr float kColorScale = 0.3f;
  static constexpr float kSpecularScale = 0.15f;
  const float center_x = host_.GetFramebufferWidthF() * 0.5f;
  const float center_y = host_.GetFramebufferHeightF() * 0.5f;
  const float radius_x = host_.GetFramebufferWidthF() * 0.4f;
  const float radius_y = host_.GetFramebufferHeightF() * 0.4f;

  lights_.clear();
  lights_.reserve(kMaxLights);
  for (uint32_t i = 0; i < kMaxLights; ++i) {
    const float angle = static_cast<float>(i) * 2.f * static_cast<float>(M_PI) / static_cast<float>(kMaxLights);
    vector_t position{center_x + radius_x * cosf(angle), center_y + radius_y * sinf(angle), kLightZ, 1.f};
    auto &light = lights_.emplace_back(i, position, kLightRange, 1.f, 0.f, 0.f);

    const float *color = kFrontColors[i];
    light.SetAmbient(0.f, 0.f, 0.f);
    light.SetDiffuse(color[0] * kColorScale, color[1] * kColorScale, color[2] * kColorScale);
    light.SetSpecular(color[0] * kSpecularScale, color[1] * kSpecularScale, color[2] * kSpecularScale);

    // Back colors are the complement of the front colors, so back faces are visibly different.
    const float back_color[3] = {1.f - color[0], 1.f - color[1], 1.f - color[2]};
    light.SetBackAmbient(0.f, 0.f, 0.f);
    light.SetBackDiffuse(back_color[0] * kColorScale, back_color[1] * kColorScale, back_color[2] * kColorScale);
    light.SetBackSpecular(back_color[0] * kSpecularScale, back_color[1] * kSpecularScale,
                          back_color[2] * kSpecularScale);
  }

  Pushbuffer::Begin();
  Pushbuffer::Push(NV097_SET_CULL_FACE_ENABLE, false);
  Pushbuffer::Push(NV097_SET_DEPTH_TEST_ENABLE, false);
  Pushbuffer::Push(NV097_SET_COLOR_MATERIAL, NV097_SET_COLOR_MATERIAL_ALL_FROM_MATERIAL);
  Pushbuffer::PushF(NV097_SET_SCENE_AMBIENT_COLOR, 0.05f, 0.05f, 0.05f);
  Pushbuffer::PushF(NV097_SET_SCENE_AMBIENT_COLOR_BACK, 0.02f, 0.02f, 0.1f);
  Pushbuffer::PushF(NV097_SET_MATERIAL_EMISSION, 0.f, 0.f, 0.f);
  Pushbuffer::PushF(NV097_SET_MATERIAL_EMISSION_BACK, 0.f, 0.f, 0.f);
  Pushbuffer::PushF(NV097_SET_MATERIAL_ALPHA, 1.f);
  Pushbuffer::PushF(NV097_SET_MATERIAL_ALPHA_BACK, 1.f);

  // Pow 16, for both front and back.
  const float specular_params[]{-0.803673, -2.7813, 2.97762, -0.64766, -2.36199, 2.71433};
  for (uint32_t i = 0, offset = 0; i < 6; ++i, offset += 4) {
    Pushbuffer::PushF(NV097_SET_SPECULAR_PARAMS + offset, specular_params[i]);
    Pushbuffer::PushF(NV097_SET_SPECULAR_PARAMS_BACK + offset, specular_params[i]);
  }

  // The vertex buffer was rewritten, so any vertices the GPU cached from it are stale.
  Pushbuffer::Push(NV097_BREAK_VERTEX_BUFFER_CACHE, 0);
  Pushbuffer::End();
}

void LightingTests::Deinitialize() {
  // Other suites draw inline vertices and expect lighting to be off.
  ClearVertexArrays();
  Pushbuffer::Begin();
  Pushbuffer::Push(NV097_SET_LIGHTING_ENABLE, false);
  Pushbuffer::Push(NV097_SET_SPECULAR_ENABLE, false);
  Pushbuffer::Push(NV097_SET_LIGHT_TWO_SIDE_ENABLE, false);
  Pushbuffer::Push(NV097_SET_LIGHT_ENABLE_MASK, NV097_SET_LIGHT_ENABLE_MASK_LIGHT0_OFF);
  Pushbuffer::Push(NV097_SET_CULL_FACE_ENABLE, true);
  Pushbuffer::End();
  host_.WaitForGPUIdle();

  lights_.clear();
  if (vertex_buffer_) {
    MmFreeContiguousMemory(vertex_buffer_);
    vertex_buffer_ = nullptr;
  }

  TestSuite::Deinitialize();
}

void LightingTests::SetupLighting(bool lit, uint32_t num_lights, bool two_sided) {
  uint32_t enable_mask = NV097_SET_LIGHT_ENABLE_MASK_LIGHT0_OFF;
  if (lit) {
    for (uint32_t i = 0; i < num_lights; ++i) {
      lights_[i].Commit(host_);
      enable_mask |= lights_[i].light_enable_mask();
    }
  }

  Pushbuffer::Begin();
  Pushbuffer::Push(NV097_SET_LIGHTING_ENABLE, lit);
  Pushbuffer::Push(NV097_SET_SPECULAR_ENABLE, lit);
  Pushbuffer::Push(NV097_SET_LIGHT_TWO_SIDE_ENABLE, lit && two_sided);
  Pushbuffer::Push(NV097_SET_LIGHT_ENABLE_MASK, enable_mask);
  // Used as the vertex color when lighting is disabled.
  Pushbuffer::Push(NV097_SET_DIFFUSE_COLOR4I, 0xFF8090A0);
  Pushbuffer::Push(NV097_SET_SPECULAR_COLOR4I, 0x00000000);
  Pushbuffer::End();
}

void LightingTests::BindVertexArrays() const {
  ClearVertexArrays();

  auto bind = [](uint32_t index, const float *data) {
    Pushbuffer::Push(NV097_SET_VERTEX_DATA_ARRAY_FORMAT + index * 4,
                     MASK(NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE, NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_F) |
                         MASK(NV097_SET_VERTEX_DATA_ARRAY_FORMAT_SIZE, 3) |
                         MASK(NV097_SET_VERTEX_DATA_ARRAY_FORMAT_STRIDE, sizeof(LitVertex)));
    Pushbuffer::Push(NV097_SET_VERTEX_DATA_ARRAY_OFFSET + index * 4, reinterpret_cast<uint32_t>(data) & 0x03FFFFFF);
  };

  Pushbuffer::Begin();
  bind(NV2A_VERTEX_ATTR_POSITION, vertex_buffer_->position);
  bind(NV2A_VERTEX_ATTR_NORMAL, vertex_buffer_->normal);
  Pushbuffer::End();
}

void LightingTests::ClearVertexArrays() {
  Pushbuffer::Begin();
  for (uint32_t index = 0; index < 16; ++index) {
    Pushbuffer::Push(NV097_SET_VERTEX_DATA_ARRAY_FORMAT + index * 4,
                     MASK(NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE, NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_F));
  }
  Pushbuffer::End();
}

void LightingTests::DrawVertices(uint32_t num_vertices) {
  // Each pass over the vertex buffer is its own begin/end block, which keeps the number of NV097_DRAW_ARRAYS methods
  // per block bounded.
  uint32_t start = 0;
  while (num_vertices) {
    Pushbuffer::Begin();
    Pushbuffer::Push(NV097_SET_BEGIN_END, TestHost::PRIMITIVE_TRIANGLES);
    while (num_vertices && start < kBufferVertices) {
      const uint32_t count = std::min(num_vertices, kVerticesPerDrawArrays);
      Pushbuffer::Push(NV097_DRAW_ARRAYS,
                       MASK(NV097_DRAW_ARRAYS_COUNT, count - 1) | MASK(NV097_DRAW_ARRAYS_START_INDEX, start));
      start += count;
      num_vertices -= count;
    }
    Pushbuffer::Push(NV097_SET_BEGIN_END, NV097_SET_BEGIN_END_OP_END);
    Pushbuffer::End();
    start = 0;
  }
}

void LightingTests::Test(const std::string &test_name, bool lit, uint32_t num_lights, bool two_sided,
                         uint32_t num_vertices) {
  host_.SetVertexShaderProgram(nullptr);
  host_.SetupFixedFunctionPassthrough();
  SetupLighting(lit, num_lights, two_sided);
  BindVertexArrays();
  // The final color includes specular, so that it is used. FinishDraw changes the combiner outside of sustained mode,
  // so this is set every frame.
  host_.SetFinalCombiner0Just(TestHost::SRC_SPEC_R0_SUM);

  host_.PrepareDraw(0xFF222222);

  auto results = Profile(test_name, kIterations, [num_vertices]() {
    Pushbuffer::DeferredSubmitScope deferred;
    DrawVertices(num_vertices);
  });

  // Outside of sustained mode FinishDraw draws a results overlay with inline vertices, which must not be lit. Sustained
  // frames skip the overlay, so the state is left alone to keep it out of the measurement.
  if (!host_.IsSustainedCaptureActive()) {
    ClearVertexArrays();
    SetupLighting(false, 0, false);
  }

  host_.FinishDraw(suite_name_, test_name, results);
}
