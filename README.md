# 骑览 BikeHud

![BikeHud 开源骑行导航码表产品示意图](images/bikehud-ride.png)

骑览（BikeHud）是一套自行车导航码表。手机负责定位、搜索目的地和规划骑行路线，并把周围路网准备好；苑学 1.54 寸屏（ESP32-S3）通过蓝牙接收数据，在本地绘制地图和骑行信息。

开发板无法运行高德 SDK，也没有 SD 卡存放全国离线瓦片。因此地图由手机按当前位置下载矢量路网，压缩后发给码表，由码表绘制。速度、转向、剩余距离、坡度和天气在码表上单独刷新，不依赖下一帧地图。

| | |
| --- | --- |
| 名称 | 骑览 BikeHud |
| 发布版本 | [1.1](https://github.com/Rengar-Yang/bikehud/releases/tag/v1.1) |
| 手机应用 | BikeHud 2.15，`com.bikehud.nav` |
| 固件 | 2.6 |
| 地图协议 | v3 |
| 蓝牙名称 | `BikeHud` |
| 许可 | [MIT](LICENSE) |
| 视频 | [成本不到100元的自制带导航自行车码表](https://www.bilibili.com/video/BV1Wj1KzRES4/) |

[下载 Android 调试包](https://github.com/Rengar-Yang/bikehud/releases/download/v1.1/BikeHud.apk) · [下载码表应用固件](https://github.com/Rengar-Yang/bikehud/releases/download/v1.1/bikehud.bin) · [查看安装说明和校验值](https://github.com/Rengar-Yang/bikehud/releases/tag/v1.1)

`bikehud.bin` 仅用于已有相同分区表的码表，写入应用分区 `0x10000`。首次烧录请按下方固件编译说明完整烧录。

## 路线规划与地形

以下为功能示意图，实机画面见下方。手机端先选终点，再从顶部添加途经点。码表端的山体随高程变化，路面保持平整。

![添加和调整途经点](images/bikehud-plan.png)

![海拔、爬升与下降](images/bikehud-grade.png)

## 实机界面

[介绍视频](https://www.bilibili.com/video/BV1Wj1KzRES4/)里可以看到实际骑行时的画面。路线上的上坡和下坡会标出来，导航条同时给出坡度。

![上坡提示](images/grade.jpg)

缩放到最大进入第三人称视角。导航语音由手机合成，经蓝牙在码表喇叭播放。

![缩放到最大进入第三人称视角](images/chase.jpg)

![码表带语音导航](images/voice.jpg)

短按 BOOT 可在地图和仪表页之间切换。

![可切换至仪表模式](images/dashboard.jpg)

## 功能

- 搜索目的地，按骑行路线导航；偏离路线后自动重新规划。先选终点，在顶部点「＋ 途经点」后搜索或点地图，最多添加 8 个。点名称可更换，点上下箭头可排序，点 × 可删除。点「我的位置」展开或收起列表。
- 导航时，点「路线全览」查看整条路线，再点「返回跟随」。普通地图点击不会改掉导航终点。通过途经点后，偏航重算只规划尚未通过的地点。模拟全程和倍速调整仅在开发者模式下显示。
- 第三人称跟车画面优先对齐右侧平行的骑行道。缺少车道数据时，仅对匹配道路中心的主路和街道估算靠右位置。此效果仅用于画面显示，无法确认车道是否允许通行，请以现场标线和标志为准。
- 码表支持平面与 2.5D 两种视角，车头朝上或正北朝上，并可随车速和转弯距离自动缩放。
- 路网来自 [OpenFreeMap](https://openfreemap.org/) 矢量瓦片，国内可直接访问。已经走过的区域在手机上缓存 30 天。
- 显示红绿灯、电子眼、限速，以及超市、地铁站、厕所等兴趣点。兴趣点可由高德数据补全。
- 显示路线上的上坡与下坡、当前坡度，以及前方坡度。
- 手机将系统语音合成为 Opus，由码表喇叭播出。
- 显示天气、电量和全程进度。手机锁屏后，定位与发图仍在前台服务中继续。
- 亮度、配色、缩放、清爽模式、地名和音量在手机与码表之间双向同步。

## 硬件要求

码表与小智固件使用同一块屏幕和同一路 I2S 喇叭，没有独立音频芯片。烧录骑览会替换板上现有固件。配对时蓝牙名称仍是 `BikeHud`。

| 项目 | 规格 |
| --- | --- |
| 主控 | ESP32-S3，240 MHz |
| 存储 | 16 MB Flash，八线 PSRAM |
| 屏幕 | 240×240 |
| 手机 | Android 8.0（API 26）及以上，支持低功耗蓝牙 |

引脚定义见 `firmware/main/board.h`。

## 使用方法

### 1. 安装应用

将 `BikeHud.apk` 安装到手机。这是调试签名的安装包，不经过应用商店。安装时需要允许来自此来源的应用。

也可以用 Android Studio 打开 `android` 目录自行编译。自行编译时，高德地图 Key 必须改用本机调试证书的 SHA1，见下一节。

### 2. 申请高德 Key

路网底图不需要高德。手机上的地图、目的地搜索、骑行规划、天气和兴趣点需要两把高德 Key。Key 只保存在手机本地，不要提交到仓库。

在 [高德开放平台控制台](https://console.amap.com/dev/key/app) 注册并登录，按页面提示完成开发者认证。说明文档：[Web 服务 Key](https://developer.amap.com/api/webservice/create-project-and-key)、[Android 地图 Key](https://developer.amap.com/api/android-sdk/guide/create-project/get-key/)。

1. 打开「应用管理」，点击「创建新应用」，例如命名为 `BikeHud`。
2. 在该应用下添加两把 Key。服务平台选定后不能修改；选错时再添加一把。两把 Key 不能互换。

**地图 Key** 的服务平台选择「Android 平台 SDK」，用于手机屏幕上的高德地图（依赖 `com.amap.api:3dmap`）。

| 项 | 内容 |
| --- | --- |
| PackageName | `com.bikehud.nav` |
| 调试版 SHA1 | 安装本仓库的 `BikeHud.apk` 时填写 `68:80:93:6D:3D:A6:B9:B9:23:AB:69:B1:B5:38:8F:62:53:2A:4D:39` |
| 发布版 SHA1 | 尚无正式签名证书时，与调试版填写同一值 |

自行编译时不要使用上面的 SHA1。在 PowerShell 中读取本机调试证书：

```powershell
keytool -list -v -keystore "$env:USERPROFILE\.android\debug.keystore" -alias androiddebugkey -storepass android -keypass android
```

使用输出中的 `SHA1`。`keytool` 位于 JDK 的 `bin` 目录，Android Studio 自带的 JBR 中也有。默认调试证书密码为 `android`。

**Web 服务 Key** 的服务平台选择「Web 服务」，用于搜索、地理编码、路径规划和兴趣点。

- IP 白名单留空。手机出口地址不固定，填写固定服务器地址会导致请求被拒绝。
- 不要开启数字签名或安全密钥。应用只在请求中携带 Key，不计算签名。
- 若创建时需要选择服务，勾选以下项目。缺少对应权限时，接口会返回权限错误或 `USERKEY_PLAT_NOMATCH`：
  - 地理编码、逆地理编码
  - 输入提示
  - 天气查询
  - 骑行路径规划
  - 驾车路径规划 2.0（沿骑行路线估算红绿灯数量，不用于驾车导航）
  - 搜索 POI（多边形搜索，用于红绿灯、电子眼、超市、地铁站等）

个人开发者账号有每日调用配额。兴趣点较多时，高德可能暂时不返回数据，应用会稍后重试。配额可在控制台的应用页面查看。

打开应用，进入设置页的「高德 Key」，分别填入「地图 Key」和「Web 服务 Key」，点击「保存 Key」。

### 3. 开始导航

1. 打开码表，确认蓝牙名称为 `BikeHud`。
2. 首次打开应用时允许定位、蓝牙和通知权限。点击顶部的「点此连接码表」，状态变为「码表已连接」。
3. 在「搜索目的地」中输入地点并选择提示结果。也可以在地图上点选地面、建筑，或长按放下目的地。
4. 点击「开始导航」。可以关闭手机屏幕，导航会继续。结束时点击「结束」。

码表在地图尚未传完时会先显示速度和导航提示；周围路网下载完成后，地图逐步出现。再次经过已缓存区域时，地图会更快显示。

### 4. 码表按键

| 操作 | 结果 |
| --- | --- |
| 上键 / 下键 | 放大 / 缩小 |
| 两键同时长按 | 恢复默认缩放 |
| BOOT 短按 | 在地图和仪表页之间切换 |
| BOOT 长按 | 进入码表设置 |

### 5. 显示与地图

设置可在手机或码表上修改，连接后会互相同步。

- 亮度、白天 / 夜间 / 自动配色、平面或 2.5D、车头朝上或正北朝上。
- 默认缩放、自动缩放、走过的路线（变灰或擦除）、位置预判。
- 路程进度环、清爽模式（隐藏兴趣点和红绿灯提示）、地名、喇叭音量。
- 地图内容中可开关建筑物，以及红绿灯、摄像头、地铁站等兴趣点类别。
- 「高德兴趣点」打开后，超市、地铁站等优先使用高德数据。

## 工作方式

手机获取 GNSS 位置，调用高德规划骑行路线，并从 OpenFreeMap 拉取当前位置附近的矢量瓦片。瓦片、路线、坡度和兴趣点被整理成一帧相对坐标的矢量数据，deflate 压缩后经蓝牙分片发送。码表解压后在 240×240 屏幕上绘制，并根据后续定位在本地移动视角。

语音由手机的系统 TTS 生成，编码为 24 kHz、每包 60 ms 的 Opus，再交给码表播放。解码参数必须与 `Speech.kt` 和固件保持一致。

## 从源码构建

```
android/       Kotlin 应用
firmware/      ESP-IDF 固件
BikeHud.apk    调试安装包
```

### Android

使用 Android Studio 打开 `android`。编译参数为 `minSdk` 26、`compileSdk` 34、Kotlin 1.9、Android Gradle Plugin 8.2。工程位于中文路径时，`android/gradle.properties` 中已设置 `android.overridePathCheck=true`。

`android/local.properties`、Gradle 缓存和构建产物不纳入版本库。

### 固件

需要 ESP-IDF 5.4.1，目标芯片为 `esp32s3`。组件版本写在 `firmware/main/idf_component.yml`，并锁定于 `firmware/dependencies.lock`（LVGL 9.2、esp_lvgl_port、esp-opus-encoder）。首次编译时，组件管理器会下载到 `managed_components`，该目录不纳入版本库。

源码放在中文路径下时，xtensa-gcc 可能崩溃。`firmware/build.ps1` 会先把工程同步到 `D:\nav-firmware` 再编译，并且使用本机的 ESP-IDF 路径：

- `D:\ESP32IDF\v5.4.1\esp-idf`
- `D:\ESP32IDF\MYTOOL`

其他环境请修改脚本中的路径，或在英文路径下直接使用 `idf.py`：

```powershell
cd firmware
idf.py --ccache set-target esp32s3
idf.py build
idf.py -p COM9 -b 460800 flash
```

本机亦可执行：

```powershell
cd firmware
.\build.ps1
.\build.ps1 -p COM9 -b 460800 build flash
```

进入下载模式时按住 BOOT。脚本在英文编译目录启用 ccache，缓存目录为 `D:\ccache`。固件产物为 `build\bikehud.bin`。完整的 `sdkconfig` 由本地生成，不纳入版本库；默认配置在 `sdkconfig.defaults` 与 `sdkconfig.defaults.esp32s3`。

## 通信协议

协议为小端字节序。手机根据码表回传的固件版本启用扩展，实现位于 `Proto.kt` 与 `firmware/main/nav_model.cc`。

| 首字节 | 内容 |
| --- | --- |
| `0x01` | 导航状态，基础包 77 字节。固件 2.5 及以上且 MTU 足够时，路线有高程数据则追加两个 uint16，分别表示全程爬升和下降米数。含速度、朝向、转弯距离、剩余距离、预计时间、转向、坐标、路名、限速、红绿灯、电子眼、进度和坡度 |
| `0x05` | 地图帧头：中心坐标、原始长度、压缩长度、CRC、帧号 |
| `0x02` | 压缩后的地图分片 |
| `0x06` | 提交当前帧 |
| `0x07` | 手机写入显示设置 |
| `0x08` | 请求码表回传当前设置 |
| `0x0A` | Opus 语音包 |

地图帧使用相对帧中心的米制折线，包含道路、街区、水系、建筑、地名、兴趣点和坡度。经纬度换算为 `111320·cos(lat)` 与 `110540`，手机和固件使用同一系数。显示设置的编号定义在 `firmware/main/settings.h`，已有编号不要改动。

## 地形与海拔

- 固件 2.6 起，2.5D 和第三人称的道路、车道线、导航路线和车标共用水平面，山体和周围景物保留起伏。路线颜色和坡度信息仍按实际高程计算。

- 2.5D 和第三人称视角使用同一份高度网格。手机异步下载 [Mapzen Terrain Tiles](https://registry.opendata.aws/terrain-tiles/)，采用 [Terrarium 编码](https://github.com/tilezen/joerd/blob/master/docs/formats.md#terrarium)，详见[高程数据来源及署名](https://github.com/tilezen/joerd/blob/master/docs/attribution.md)。请求会向瓦片服务发送当前区域的瓦片编号，手机缓存最近下载的 48 张瓦片。
- 平面视角不绘制地形。导航时底部轮换显示路名、坡度提示和高度摘要，临近转弯时优先显示导航提示。海拔是当前位置的地表估计值，+ 和 - 分别表示当前规划路线的总爬升和总下降，并非已骑行累计值。高架、桥梁和隧道的实际路面高度可能不同。
- 地形数据与路线坡度独立获取。无地形时沿用原地图投影，有路线坡度时仍显示上坡、下坡和爬升下降数据。
- v3 地图帧末尾可选记录 23。两个 int16 表示网格中心相对地图帧中心的东、北偏移米数。随后为 49 × 49 个 int16 海拔米数，间隔 64 米，行从南向北，列从西向东。整个记录共 4807 字节，参与地图帧压缩。

## 许可

本项目以 [MIT 许可证](LICENSE) 发布。
