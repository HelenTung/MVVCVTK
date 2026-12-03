// 测试用途：声明正交裁剪算法、着色器预览和应用任务测试套件。
#pragma once

// 整卷裁切确认段基准入口；需要显式尺寸与真实规模内存，不注册为常规用例。
int RunCropAlgorithmBenchmark(int argc, char* argv[]);

class CropShaderPreviewSuite final {
public:
    int GetFailCount() const;
};

class AppTaskSuite final {
public:
    int GetFailCount() const;
};

class CropAlgorithmSuite final {
public:
    int GetFailCount() const;
};
