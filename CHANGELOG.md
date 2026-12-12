# Nimby3D 0.2.0

[中文更新说明](#中文更新说明) · [Windows download](https://github.com/adaihappyjan/NIMBY-3D/releases/download/v0.2.0/Nimby3D-0.2.0-win64.zip)

### Updating from 0.1.x

1. Close the game. Extract **Nimby3D-0.2.0-win64.zip** into a new folder.
2. Open **Nimby3D.exe** there and choose **Update & Play**. For a new installation, choose **Install & Play**.
3. To pick up icon changes, save in NIMBY Rails and click **Refresh save data** in the manager. You can also turn on **Auto-sync saves**.

### Platform signs

With a NIMBY Rails 1.20 save, signs show the station’s own PNG icon first. Otherwise, they show up to nine different icons from lines that stop there. At interchanges, three or more icons sit below the name. Long names wrap at word boundaries.

Keep your local or Workshop icon pack installed when refreshing. Older saves and stations without a readable PNG keep their names. SVG artwork is not rendered. An unreadable icon no longer stops track data from being exported.

### Third person

**Nimby3D-chan v2** is the only bundled player figure. Press **Ctrl+F10**, then **C** to see her. Updating preserves a VRM you selected in the manager or a decision to remove the figure. To restore the default, open **Player figure → Choose VRM model…** and select `manager/payload/nimby3d_avatar.vrm` in the new folder.

Road vehicles and boats are still included. Train models come from your train mods. Shader packs and icon packs are separate downloads.

### Train models and diagnostics

- The train editor imports embedded PNG and JPEG base-color textures from GLB files. It can generate two lighter levels of detail from one model.
- Export a model while the game is running. The add-on checks for changes and reloads the model without a restart. It retries files that were unavailable during export.
- Open **Check-up** on the Home page to see which models loaded, which files were skipped and why. The manager also checks for new releases.

### How it runs

Nimby3D compiles its own add-on and shaders. It does not rebuild or patch the NIMBY Rails executable on disk. It reads saves and map data locally. The installer adds files to the game folder, and exporting a train model writes to the selected mod.

[ReShade](https://reshade.me/) loads the add-on inside the game process and hooks graphics calls. [ReShade’s hook implementation](https://github.com/crosire/reshade/blob/v6.8.0/source/hook_manager.cpp#L87-L103) can replace function pointers at runtime. Nimby3D also installs a window message handler for 3D controls, reads live train data from process memory, and redraws the scene using Direct3D 11. These operations change rendering and input handling. The add-on does not write back train positions, schedules or balances.

---

## 中文更新说明

### 从 0.1.x 更新

1. 退出游戏，把 **Nimby3D-0.2.0-win64.zip** 解压到新文件夹。
2. 启动新目录里的 **Nimby3D.exe**，点击 **更新并开始游戏**。第一次使用请选择 **安装并开始游戏**。
3. 更换图标后，先在游戏中保存，再到管理器点 **更新存档数据**，也可以打开 **自动同步存档**。

### 站名牌

NIMBY Rails 1.20 存档优先显示车站自己的 PNG 图标。车站没有可用图标时，站牌最多显示 9 个不同的停靠线路图标。3 个及以上图标排在站名下方，长站名按单词换行。

更新数据时请保留本地或创意工坊图标包。旧存档和没有可用 PNG 的车站保留文字站名。暂不渲染 SVG。个别图标损坏不会中断轨道数据导出。

### 第三人称

**NIMBY3D 娘 v2** 是唯一随包提供的人物。按 **Ctrl+F10**，再按 **C** 即可查看。更新会保留你在管理器中自选的 VRM 或已移除人物的设置。要恢复默认人物，请在 **人物模型 → 选择 VRM 模型…** 中选择新目录里的 `manager/payload/nimby3d_avatar.vrm`。

汽车和船只仍随包提供。列车模型由列车模组提供，光影包与图标包需要单独安装。

### 列车模型与体检

- 编辑器支持导入 GLB 内嵌的 PNG 和 JPEG 基础色贴图，可从一个精细模型生成两级轻量模型。
- 游戏运行中也能导出模型。插件会检测变化并重新载入，暂时打不开的文件会稍后重试。
- 主页的 **体检** 会列出哪些模型已载入、哪些文件被跳过以及原因。管理器也会提示新版本。

### 运行方式

Nimby3D 编译自己的插件和着色器，保留磁盘上的游戏可执行文件。存档和地图数据只在本机读取。安装器会在游戏目录添加文件，导出列车模型会写入所选模组目录。

[ReShade](https://reshade.me/) 在游戏进程中加载插件并挂接图形调用，[挂接过程](https://github.com/crosire/reshade/blob/v6.8.0/source/hook_manager.cpp#L87-L103)可在运行时替换函数指针。Nimby3D 还会接管窗口消息以处理 3D 操作，读取进程内存中的实时列车数据，并用 Direct3D 11 重绘场景。显示和输入处理会改变，插件不会写回列车位置、时刻表或资金。
