// =============================================================================
// stb 的唯一实现 TU。
//
// stb 是"头文件里带实现"的库：STB_IMAGE_IMPLEMENTATION / STB_IMAGE_WRITE_IMPLEMENTATION
// 在整份二进制里各自只能出现一次，所以实现集中在这里；asset.cpp / gltf.cpp /
// 游戏侧 / mc-smoke 只 include 裸头拿声明。
// =============================================================================
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>
