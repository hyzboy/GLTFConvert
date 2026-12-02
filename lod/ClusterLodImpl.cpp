// vendored clusterlod 的实现 TU（唯一一份）
//
// 上游要求：恰好一个源文件先 include "meshoptimizer.h"，再 define
// CLUSTERLOD_IMPLEMENTATION，最后 include clusterlod.h。其余 TU 只 include 头文件。
// 详见 lod/clusterlod.h 顶部的 provenance 说明与 doc/meshlet-lod-build-contract.md §1。

#include "meshoptimizer.h"

#define CLUSTERLOD_IMPLEMENTATION
#include "clusterlod.h"
