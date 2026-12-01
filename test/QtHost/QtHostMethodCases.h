// 测试用途：声明 Qt 宿主方法回归的共享辅助及各套件入口。
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct ImageDescriptor;

void CheckRealDerivedLabelSnapshot(const ImageDescriptor& image, const std::vector<std::int32_t>& values,
    const std::function<void(bool, const char*)>& check);

bool GetCaseResult(bool isExpected, const char* caseName);
const std::string& GetMethodExecutable();
void SetMethodExecutable(std::string executable);

int GetLoadFailCount();
int GetConsumerContractFailCount();
int GetRenderProductFailCount();
int GetViewFailCount();
int GetHistogramExportFailCount();
int GetCropFailCount();
int GetCropLifecycleFailCount();
int GetCropArchiveFailCount();
int GetCropTreeUxFailCount();
int GetCropRealFailCount();
int GetGapFailCount();
int GetPartSceneFailCount();
int GetExportFailCount();
int GetLifecycleFailCount();
int GetLabelMapFailCount();
int StartLifecycleDeathCase(std::string_view caseName);
