// 测试用途：并发压力验证 TestRecordWriter 的记录分发在多写者/读者下不丢记录、不产生悬空引用。
#pragma once

namespace Manual {
// 返回 0 表示并发一致性与回调快照断言全部通过；失败时 stderr 给出具体项。
int RunRecordWriterStress();
// 回调重入契约：onChanged 内查询/新增/StopPending 不持锁死锁，终态身份保持稳定。
int RunRecordWriterReentry();
}
