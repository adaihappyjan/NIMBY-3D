<div align="center">

<a href="https://github.com/adaihappyjan/NIMBY-3D/releases/latest"><img src="docs/images/banner.zh.webp" alt="Nimby3D：在游戏窗口里，把你的 NIMBY Rails 线路变成 3D" width="100%"></a>

<br>

[English](README.md) &nbsp;·&nbsp; **简体中文**

<br>

<a href="https://github.com/adaihappyjan/NIMBY-3D/releases/latest/download/Nimby3D-0.2.0-win64.zip"><img src="https://img.shields.io/badge/%E4%B8%8B%E8%BD%BD-Nimby3D%200.2.0%20Windows%20%E7%89%88-2EE6C8?style=for-the-badge&labelColor=0B1220" alt="下载 Nimby3D 0.2.0 Windows 版" height="40"></a>

<a href="https://store.steampowered.com/app/1134710/NIMBY_Rails/"><img src="https://img.shields.io/badge/NIMBY%20Rails-Steam-1b2838?style=flat-square&logo=steam&logoColor=white" alt="Steam 上的 NIMBY Rails"></a>
<img src="https://img.shields.io/badge/Windows-10%20%7C%2011%20(64%20%E4%BD%8D)-3A9BFF?style=flat-square" alt="Windows 10 或 11，64 位">
<img src="https://img.shields.io/badge/DirectX-11-8B7CFF?style=flat-square" alt="DirectX 11">
<a href="LICENSE"><img src="https://img.shields.io/badge/%E8%AE%B8%E5%8F%AF-MIT-2EE6C8?style=flat-square" alt="MIT 许可"></a>
<a href="https://github.com/adaihappyjan/NIMBY-3D/releases"><img src="https://img.shields.io/github/downloads/adaihappyjan/NIMBY-3D/total?style=flat-square&color=3A9BFF&label=%E4%B8%8B%E8%BD%BD%E9%87%8F" alt="下载量"></a>
<a href="https://github.com/adaihappyjan/NIMBY-3D/stargazers"><img src="https://img.shields.io/github/stars/adaihappyjan/NIMBY-3D?style=flat-square&color=8B7CFF&label=Star" alt="Star"></a>

<h3>把地图一斜，你的铁路就立起来了。</h3>

Nimby3D 在<b>游戏自己的窗口里</b>把 NIMBY Rails 的地图变成 3D 世界：<br>
地形，地面、高架和隧道里的轨道，车站和列车，全部来自你的存档和游戏自带的地图。<br>
照常玩你的游戏；想看看的时候，按住鼠标中键拖一下就行。

[功能](#功能) · [快速开始](#快速开始) · [按键](#游戏内按键) · [列车模型](#给你的列车模组做-3d-模型) · [源码与技术栈](#源码与技术栈) · [常见问题](#常见问题)

</div>

<br>

<img src="docs/images/station.webp" alt="蒙特利尔的一座车站：带雨棚的站台、长椅、站名牌和天桥" width="100%">

<table>
<tr>
<td width="50%" valign="top">
<img src="docs/images/trains.webp" alt="多伦多市中心高楼之间的 GO Transit 双层客车" width="100%">
<b>列车用上模组自带的 3D 模型</b><br>
<sub>一节一节对应游戏里的列车：涂装、车门、车窗都在。</sub>
</td>
<td width="50%" valign="top">
<img src="docs/images/inside.webp" alt="停在站台旁的地铁车厢内部" width="100%">
<b>走进车厢</b><br>
<sub>用第一或第三人称在站台上走，登上旁边的车，跟着列车一起跑。</sub>
</td>
</tr>
</table>

<img src="docs/images/elevated.webp" alt="道路旁的高架地铁站和来往的车辆" width="100%">
<p align="center"><sub>高架线路、车站和桥下的街道，车流来自游戏自带的地图。</sub></p>

> [!NOTE]
**[查看 0.2.0 更新说明](CHANGELOG.md#中文更新说明)** · 支持 NIMBY Rails 1.20 站牌图标，加入 NIMBY3D 娘 v2 和列车模型贴图。

> 随包仅提供 NIMBY3D 娘 v2 这一个人物模型，另含道路车辆和船只。列车模型由列车模组提供，光影包与站牌图标包需要单独安装。

## 功能

<table>
<tr>
<td width="33%" valign="top">

### 🏔️ 真实的地面
地形来自游戏自带的高程数据；田野、森林、水面按地表类型绘制，湖泊和河流有波光和涟漪。

</td>
<td width="33%" valign="top">

### 🛤️ 把你的铁路建出来
道砟、轨枕和钢轨；带桥墩的高架、隧道和带顶棚的坡道；每座车站都有站台、雨棚、信号机和天桥。站名牌上带有车站自己的图标，或者停靠线路的图标。

</td>
<td width="33%" valign="top">

### 🚆 会动的列车
游戏里的列车用模组自带的 3D 模型绘制，夜里车窗会亮。没有模型的列车显示为长度正确的车厢。

</td>
</tr>
<tr>
<td valign="top">

### 🏙️ 整座城市
建筑、道路、桥梁、路灯、车流和船只，全部来自游戏自带的地图，不需要另外下载。

</td>
<td valign="top">

### 🌤️ 天空和时间
昼夜跟随游戏时钟，太阳位置是真实的；有体积云、天气和阴影。

</td>
<td valign="top">

### 🚶 走路和乘车
切到第三人称，可以看到 NIMBY3D 娘 v2 或自选的 VRM 人物。按 <kbd>R</kbd> 上车，看着沿线风景过去。

</td>
</tr>
<tr>
<td valign="top">

### 🎛️ 一键管理
安装并开始游戏、更新存档数据、自动同步、停用、卸载。它会列出放进游戏文件夹的每一个文件；**体检** 会用大白话告诉你，上一次游戏里插件读到了什么、拒绝了什么。

</td>
<td valign="top">

### 🎨 你想要的样子
游戏内面板（<kbd>F10</kbd>）里有全部设置和从“最高”到“最低”的预设，还可以选用 Minecraft Iris / OptiFine 光影包。

</td>
<td valign="top">

### 🧰 列车编辑器
一步步为你自己的列车模组制作 3D 模型，也可以导入在 Blender 里做好的模型。

</td>
</tr>
</table>

## 快速开始

**1.** [下载 **Nimby3D-0.2.0-win64.zip**](https://github.com/adaihappyjan/NIMBY-3D/releases/latest/download/Nimby3D-0.2.0-win64.zip)。

**2.** 右键点击 ZIP →“**全部解压缩…**”。

**3.** 打开解压出来的文件夹，双击 **Nimby3D.exe**。
<sub>如果 Windows 提示“Windows 已保护你的电脑”，点 **更多信息 → 仍要运行**。程序没有代码签名。</sub>

**4.** 点 **安装并开始游戏**。NIMBY Rails 会带着 Nimby3D 启动。

**5.** 在游戏里按住**鼠标中键**向下拖，地图就会倾斜成 3D。

<sub>修改线路后点 **更新存档数据**，或者打开 **自动同步存档**。不需要另外安装任何东西：Nimby3D 自带 Python。</sub>

<img src="docs/images/manager.webp" alt="Nimby3D 程序：开始游戏、更新存档、自动同步和卸载，以及游戏、插件和存档数据卡片" width="100%">

**需要：** Windows 10 或 11（64 位）、Steam 上的 [NIMBY Rails](https://store.steampowered.com/app/1134710/NIMBY_Rails/)、支持 DirectX 11 的显卡。光影包目前需要 NVIDIA 显卡。

## 游戏内按键

| 按键 | 作用 | | 按键 | 作用 |
|---|---|---|---|---|
| <kbd>F8</kbd> | 打开 / 关闭 3D 视图 | | <kbd>F10</kbd> | Nimby3D 设置面板 |
| 中键拖动 | 转动和倾斜（向上拖回去即回到 2D） | | <kbd>Ctrl</kbd>+<kbd>F10</kbd> | 第一人称：<kbd>W</kbd><kbd>A</kbd><kbd>S</kbd><kbd>D</kbd> 行走，<kbd>Shift</kbd> 奔跑，<kbd>空格</kbd> 跳跃 |
| 右键拖动、<kbd>W</kbd><kbd>A</kbd><kbd>S</kbd><kbd>D</kbd> | 平移 | | <kbd>C</kbd> 或 <kbd>Shift</kbd>+<kbd>F10</kbd> | 第三人称 |
| 滚轮 | 以鼠标位置为中心缩放 | | <kbd>R</kbd> | 上 / 下旁边的那节车 |
| <kbd>Ctrl</kbd>+<kbd>F8</kbd> | 地形高度 1×、2×、3×、5× | | <kbd>Shift</kbd>+<kbd>F8</kbd> | 显示地下部分 |

其他内容，包括天气、声音和车站标记，都在 Nimby3D 的 **使用教程** 页面里。

## 给你的列车模组做 3D 模型

<img src="docs/images/train-editor.webp" alt="Nimby3D 的列车编辑器" width="100%">

列车会用它所在模组里 `nimby3d` 文件夹中的 3D 模型来画；没有模型的列车显示为长度正确的车厢。**列车编辑器** 可以为创意工坊模组，以及你放在 `%USERPROFILE%\Saved Games\Weird and Wry\NIMBY Rails\mods` 里的本地模组制作这些模型：

- **一步步教我做：** 九个步骤，用 GO Transit 示例从头做一遍，从选择模组里的车辆一直到在游戏里测试。
- **直接从模组取色：** 车辆自带的俯视图放在 3D 预览旁边；点一下就能取色，车门和车窗也可以对着它对齐。
- **模板：** 动车组车厢、客车、控制车、内燃机车和箱式电力机车，自动拉伸到车辆的长宽，带三级细节（LOD）。
- **导入 GLB：** 导入你在 Blender 里做的模型。教程里的“在 Blender 里建模”一节说明了坐标轴、导出设置和命名检查清单。
- **贴图：** 材质“基础色”（Base Color）上的图片（打包在 `.glb` 里的 PNG 或 JPEG）会一起导入，并在游戏里画出来：每个模型最多 16 张，默认每边不超过 1024 像素（可选，最大 2048）。法线、粗糙度、自发光等其他贴图不使用。
- **自动生成轻量级别：** 只给一个精细模型，编辑器会自己做出另外两级细节（LOD），三角形减到大约一半和六分之一，轮廓、车门、转向架和车灯都保留。
- **不用重启：** 游戏开着也可以导出。插件会发现文件变了，几秒后就换上新模型。

## 更多

<table>
<tr><td width="24%" valign="top">🧍 <b>你的人物</b></td><td valign="top">默认使用 NIMBY3D 娘 v2。可在“人物模型”里选择自己的 VRM 或移除人物。更新会保留你的选择，自选模型只在本机使用。</td></tr>
<tr><td width="24%" valign="top">✨ <b>光影包</b></td><td valign="top">实验功能，仅 NVIDIA，默认关闭。“光影包”页管理 <code>%APPDATA%\.minecraft\shaderpacks</code> 里的 Iris / OptiFine 光影包：添加、选用、调整选项，或移到回收站。</td></tr>
<tr><td width="24%" valign="top">⚙️ <b>插件设置</b></td><td valign="top">游戏内面板的全部设置，保存在游戏文件夹的 <code>nimby3d.ini</code> 里；配置较低的电脑可以用“最高”到“最低”的预设。</td></tr>
<tr><td width="24%" valign="top">🎨 <b>外观</b></td><td valign="top">右上角的调色板按钮可以给 Nimby3D 换外观（经典、午后、困困、夜班），每套都能换成你自己的图。</td></tr>
<tr><td width="24%" valign="top">🩺 <b>体检</b></td><td valign="top">在主页上：上一次游戏里插件读了哪些模组、车辆列表和 3D 模型，多少节车厢用上了自己的模型，以及每一个被拒绝的文件和原因。<i>复制报告</i> 给出一段可以贴进问题反馈的文字，里面没有文件夹路径和你的用户名。</td></tr>
<tr><td width="24%" valign="top">🔔 <b>新版本提示</b></td><td valign="top">GitHub 上有新版本时，主页会提示。Nimby3D 最多每 12 小时问一次，不发送任何关于你或你电脑的信息；在 <i>插件设置</i> 页关掉 <i>检查新版本</i> 就不再询问。</td></tr>
<tr><td width="24%" valign="top">🌐 <b>语言</b></td><td valign="top">English 和简体中文，默认跟随 Windows，也可以自己选。</td></tr>
</table>

## 常见问题

<details>
<summary><b>Nimby3D 会修改我的存档或游戏吗？</b></summary>
<br>
Nimby3D 只读存档。安装器在游戏目录中添加 ReShade 的 <code>dxgi.dll</code>、插件和数据文件，保留原游戏可执行文件。ReShade 会在游戏进程中安装图形钩子。插件会读取内存中的实时列车数据并改变显示画面。详见<a href="CHANGELOG.md#运行方式">运行方式</a>。
</details>

<details>
<summary><b>Windows 或杀毒软件报警</b></summary>
<br>
Nimby3D 没有代码签名，所以 SmartScreen 会先问一下：点 <b>更多信息 → 仍要运行</b>。插件由 <a href="https://reshade.me">ReShade</a> 官方的插件版 <code>dxgi.dll</code> 加载；有些杀毒软件只是因为它被游戏加载而报警。
</details>

<details>
<summary><b>我的列车只是一个个方块</b></summary>
<br>
列车所在的模组带有 <code>nimby3d</code> 文件夹里的 3D 模型时，列车才会显示成真实的样子；没有模型时显示为长度正确的车厢。你可以用 <b>列车编辑器</b> 来做这个模型。如果模组带了模型，列车却还是方块，主页的 <b>体检</b> 会说明原因：某个文件被拒绝、达到了上限，或者游戏还没有告诉 Nimby3D 这是哪种列车。
</details>

<details>
<summary><b>站名牌上没有图标</b></summary>
<br>
图标需要 NIMBY Rails 1.20 的存档，并且图标是 PNG 文件。车站自己的图标优先；没有的话，站名牌显示停靠线路的图标，最多 9 个。图标是在更新存档数据时读取的，所以请保留图标模组（本地或创意工坊）；在游戏里换了图标后，先保存，再点 <b>更新存档数据</b>。旧存档、SVG 图标和没有图标的车站，站名牌上只有站名。
</details>

<details>
<summary><b>运行很卡</b></summary>
<br>
在游戏里按 <kbd>F10</kbd>，选一个更低的预设（高、中、低或最低），或者逐项调低建筑范围、阴影和云。面板会显示哪一部分在你的显卡上最耗时。
</details>

<details>
<summary><b>有东西没有显示出来</b></summary>
<br>
建了新轨道后点 <b>更新存档数据</b>，或者打开 <b>自动同步存档</b>。游戏左下角的小方块显示状态：红色 = 正在寻找位置，绿色 = 已找到，青色 = 3D，橙色 = 3D 但位置未知。Nimby3D 底部的 <b>插件日志</b> 和 <b>ReShade 日志</b> 标签页会显示发生了什么。
</details>

<details>
<summary><b>怎么删除？</b></summary>
<br>
关闭游戏，打开 Nimby3D，点 <b>卸载并删除</b>。它会先列出清单。然后删除 Nimby3D 文件夹即可。Nimby3D 自己的设置在 <code>%LOCALAPPDATA%\Nimby3D</code>。
</details>

## 源码与技术栈

| 组件 | 实现 | 源码 |
| --- | --- | --- |
| 游戏内渲染器 | C++20 编写的 ReShade 插件，通过 Direct3D 11 和 HLSL 绘制地形、铁路、车辆和植被。 | [插件入口](src/addon.cpp) · [场景着色器](src/scene_hlsl.h) |
| 光影包 | 可选后端读取 Iris/OptiFine 格式的光影包，在 OpenGL 中运行 GLSL，通过 WGL 与 Direct3D 共享显卡资源。 | [渲染接口](src/iris/bridge.h) · [光影包运行时](src/iris/runtime.h) |
| 地图与几何 | 后台线程读取 PMTiles 高程和矢量瓦片，轨道附近的建筑使用 Clipper2 裁剪。 | [瓦片加载](src/loader.h) · [地图解码](src/tiles.h) · [铁路净空](src/railcut.h) |
| 桌面管理器 | C# 启动器运行 Python 管理器，界面使用 HTML、CSS 和 JavaScript，通过 pywebview 与 WebView2 显示。 | [启动器](release/Nimby3DLauncher.cs) · [管理器](manager/app.py) · [界面](manager/ui/) |
| 模型工具 | 列车编辑器读取 GLB，导出 GOV2 网格及动画绑定数据。独立的 Python 工具生成道路车辆和船只。 | [列车编辑器](manager/trainmodel/) · [环境车辆生成器](tools/make_ambient_models.py) |

### 从源码构建

在 64 位 Windows 上安装 Python 3.10 或更高版本，在仓库根目录执行以下命令。构建使用 Zig 自带的 Clang，所需的 ReShade 头文件和 Clipper2 源码已随仓库提供。

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install ziglang==0.16.0
.\.venv\Scripts\python.exe build.py --test
.\.venv\Scripts\python.exe tests/test_trains.py
```

插件 `nimby3d.addon64`、光影包检查工具和设置定义文件输出到 `build/`。原生测试覆盖列车识别、环境车辆 GLB 加载和 HLSL 编译。若要将列车编辑器的输出与本地 GO 模型包比对，可将 `N3D_GO_REFERENCE` 指向该包的 `nimby3d` 子目录。直接游玩请下载 [Windows 发行包](https://github.com/adaihappyjan/NIMBY-3D/releases/latest)。

## 致谢

- “关于作者”页面的头像由 **PoLa** 绘制（[pixiv](https://www.pixiv.net/users/26489227)），截取自作品「水着ルビー」（[作品页](https://www.pixiv.net/artworks/110183004)），用作作者头像。角色星野ルビー（【推しの子】）的权利归其权利人所有。头像不在 Nimby3D 的许可范围内。
- Nimby3D 包含的 ReShade、Python 等组件使用各自的许可，见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## 许可

Nimby3D 以 [MIT 许可](LICENSE) 发布。这是一个玩家自制项目，与 Weird and Wry（NIMBY Rails）及 ReShade 没有关联。

<br>

<div align="center">
<img src="docs/images/logo.png" alt="" width="56"><br>
<sub>由 <a href="https://github.com/adaihappyjan">adaihappyjan</a> 为 NIMBY Rails 玩家制作 · 作者的另一个项目：<a href="https://github.com/adaihappyjan/NIMBY-Timetable-Toolkit">NIMBY 时刻表工具箱</a></sub>
</div>
