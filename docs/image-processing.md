# 图像处理（read 工具）

`read` 读取图片时通过 `src/ai/src/image.cpp` 的 `processImage` 对齐上游
`utils/image-process.ts` 的行为：解码/转换、EXIF 方向校正、按尺寸与 base64 体积限制缩放、
选择较小的 PNG/JPEG 输出并生成提示信息。

## 解码与转换

- 直接支持 inline：`image/png`、`image/jpeg`、`image/gif`、`image/webp`
- `image/bmp` 解码后转成 PNG，并附加 `[Image converted from image/bmp to image/png.]`
  或实际输出格式的提示
- 内置 BMP（24/32-bit 未压缩）与 GIF（首帧 LZW、隔行、透明色）解码器
- 系统库：
  - libpng（`PNG_FOUND`，必须）→ `PI_CPP_HAS_LIBPNG`
  - libjpeg（`JPEG_FOUND`，必须）→ `PI_CPP_HAS_LIBJPEG`
  - libwebp（`webp/decode.h` + `libwebp`，可选）→ `PI_CPP_HAS_LIBWEBP`
  - 缺少 libpng/libjpeg 时 CMake 配置直接报错；仅缺少 libwebp 时 WebP 缩放/转换降级，足以判断
    尺寸/体积且无需缩放的图片仍可原样发送；需要缩放/转换时返回
    `[Image omitted: could not be resized below the inline image size limit.]`
- JPEG 读取 APP1 段中的 EXIF Orientation（支持 XMP APP1 位于 EXIF 之前），在解码后应用
  1–8 方向变换；重新编码会剥离 EXIF。

## 缩放策略

默认 `ImageResizeOptions`（对齐上游 `image-resize-core.ts`）：

- `maxWidth = 2000`
- `maxHeight = 2000`
- `maxBytes = 4.5 * 1024 * 1024`（base64 字符数，严格小于）
- `jpegQuality = 80`

流程：

1. 图片已满足宽高且 base64 体积 `< maxBytes`：原样返回（不重编码，`wasResized=false`）
2. 否则 Lanczos3 可分离缩放至目标尺寸
3. 每轮同时尝试 PNG 与 JPEG（quality 顺序为配置值、85、70、55、40 去重），优先选择
   PNG/JPEG 中较小的；若都不满足体积限制则尺寸按 0.75 逐轮缩小直到 1x1
4. 成功缩放后追加维度提示：
   `[Image: original WxH, displayed at wxh. Multiply coordinates by X.XX to map to original image.]`

`read` 工具输出：

- 成功：文本块 `Read image file <path> [<mime>]` + 可选提示行，后接图片附件块
- 失败（无法转换或缩放）：仅文本块 `Read image file <path> [<mime>]` + 失败说明
- `structuredContent`：与上游 `toReadOutput` 对齐；成功时包含 `type/data/mimeType/note`，失败时为文本说明字符串
- 当前模型 `input` 不包含 `image` 且图片成功返回时，`details.imageUnsupportedByModel` 记录模型 id（模型能力由执行上下文传入）

`ReadToolOptions` 可覆盖 `autoResizeImages` 与 `resizeOptions`（默认自动缩放开启）。
`createReadTool(cwd, options)` 为扩展入口；运行期按执行上下文传入的模型 `input` 输出 `imageUnsupportedByModel` details；
模型级 `inputLimits.images.resize` 覆盖仍未透传。

## 测试

`tests/test_tools.cpp::testImageProcessing` 覆盖：

- 2x2 PNG 原样返回与 `probeImageSize`
- 100x100 PNG 缩放到 50x50、维度提示与 PNG 魔数
- 2x2 24-bit BMP 转 PNG 与转换提示
- 带 XMP-before-EXIF Orientation=6 的 2x1 JPEG 变为 1x2，并强制缩放验证原始维度提示
- `read` 工具使用缩放选项读取图片并返回文本提示 + 图像块
- 原有 `testReadWriteEdit` 使用真实 2x2 PNG 读取

## 已知限制

- GIF 仅解码首帧，动画 GIF 不保留动画；APNG/BMP RLE/JPEG 渐进特殊边界未覆盖
- 无 ICC 色彩管理；透明像素导出 JPEG 时与白色合成
- 不解析/保留 EXIF/ICC/XMP 元数据（输出重编码会剥离）
- `file_args` CLI `@path` 目前仍原样发送图片，不经过 `processImage` 缩放
- 缺少系统 libwebp 时无法缩放/编码 WebP；libpng/libjpeg 为构建必需依赖

## 公共光栅 API（TUI 预览用）

- `pi::ai::decodeImageRgba(bytes, mimeType, &out, &error)`：将 PNG/JPEG/WebP/GIF/BMP 解码为
  RGBA 像素（`RasterImage`），JPEG 会应用 EXIF orientation；`mimeType` 为空时尝试常见格式。
- `pi::ai::resizeImageRgba(image, width, height)`：按目标像素尺寸重采样（Lanczos3，复用内部
  `resizeRgba`），供 TUI 半块字符缩略图使用。
