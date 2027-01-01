#pragma once

#include "SceneHelpers.h"

#include <functional>
#include <utility>

extern int failures;

void expect(bool condition, const char* what, double actual, double expected);
void expectNear(const char* what, double actual, double expected, double tolerance);
double mean(const std::vector<float>& image, int channel);
double maxDifference(const std::vector<float>& a, const std::vector<float>& b);
// Writes a picture into the folder SPEKTRA_DUMP, when set, for looking at failures.
void dumpImage(const char* name, const std::vector<float>& image, uint32_t width);

using TestList = std::vector<std::pair<const char*, std::function<void()>>>;
void addMaterialTests(TestList& tests);
void addLightTests(TestList& tests);
void addOctaneTests(TestList& tests);
void addPostTests(TestList& tests);
void addNetworkTests(TestList& tests);
void addOslTests(TestList& tests);
void addKernelTests(TestList& tests);
