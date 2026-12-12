import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Dialogs
import QtQuick.Window

ApplicationWindow {
    id: root
    visible: true
    width: 1280
    height: 800
    title: "Dny管理器"

    Material.theme: rootObj.theme === "dark" ? Material.Dark : Material.Light
    Material.accent: rootObj.monetColor  // 所有控件强调色用莫奈主色

    property bool sidebarOpen: false
    property bool toolsOpen: false
    property bool networkExpanded: false
    property int selectedMonetIndex: 2  // 默认选主色系第3个（中等亮度红）
    property bool aboutOpen: false  // 致谢面板
    property bool bookmarksOpen: false
    property string currentBookmarkGroup: "全部"
    property string editPath: ""
    property string editContent: ""
    // 用显式状态切视图，而不是改子项 visible：
    // StackLayout 自己会写子项的 visible（只显示 currentIndex 那一页），
    // 之前 currentIndex 绑 editorView.visible 会跟它互相打架 → 点了"返回"有时回不去
    property bool editorOpen: false
    // 窗口移动/缩放后要把 dock 工具条的屏幕矩形重新报给 Python（上滑手势靠它判定落点）
    function syncDockRect() {
        if (dockBar && dockBar.reportRect)
            dockBar.reportRect()
    }
    onXChanged: syncDockRect()
    onYChanged: syncDockRect()
    onVisibilityChanged: syncDockRect()
    property bool editTruncated: false   // 大文件只读预览
    // 兜底：万一返回按钮被挡/点不到，Esc 也能退出编辑器
    Shortcut { sequence: "Esc"; enabled: root.editorOpen; onActivated: root.editorOpen = false }
    property string imageSource: ""
    property var fileInfo: {}

    // 拖拽刚结束的防抖标志：DragHandler 激活后松手，MouseArea 仍会补发一次 click，
    // 不拦截会触发进入目录/刷新，把列表顶掉
    property bool dragJustEnded: false
    property point dragPos: Qt.point(0, 0)
    // 从电脑拖文件进来时：悬停在哪一栏、哪一行（文件夹行会高亮，松手就传进那个目录）
    property string dropPanel: ""
    property string dropTarget: ""
    Timer { id: dragResetTimer; interval: 400; onTriggered: root.dragJustEnded = false }

    // 选中表（name -> true），放 QML 侧避免整个 ListView 重载
    property var selLeft: ({})
    property var selRight: ({})
    function selMap(p) { return p === "left" ? selLeft : selRight }
    function isSel(p, name) { return selMap(p)[name] === true }
    function setSelMap(p, map) {
        if (p === "left") selLeft = map; else selRight = map
        rootObj.syncSelection(p, Object.keys(map).filter(function(n) { return n !== ".." }))
    }
    function toggleSel(p, name, ctrl) {
        var map = ctrl ? Object.assign({}, selMap(p)) : {}
        if (ctrl && map[name]) delete map[name]
        else map[name] = true
        setSelMap(p, map)
    }
    function selectOnly(p, name) {
        var map = {}
        map[name] = true
        setSelMap(p, map)
    }
    function clearSel(p) {
        if (Object.keys(selMap(p)).length > 0) setSelMap(p, {})
    }

    // 面板切换目录/刷新时同步清空 QML 选中表
    Connections {
        target: leftPanel
        function onPathChanged() { root.clearSel("left") }
        function onEntriesChanged() { root.clearSel("left") }
    }
    Connections {
        target: rightPanel
        function onPathChanged() { root.clearSel("right") }
        function onEntriesChanged() { root.clearSel("right") }
    }

    // MCP 工具请求"选中某几项" → 在这里落到 QML 的选中表上（Python 侧摸不到这份状态）
    Connections {
        target: rootObj
        function onSelectRequested(panel, names) {
            var map = {}
            for (var i = 0; i < names.length; i++)
                if (names[i] !== "..") map[names[i]] = true
            root.setSelMap(panel, map)
        }
    }

    // 松开 Ctrl 就清掉多选高亮：Ctrl 多选只是为了"整组拖出去"，
    // 不拖了（松手/松开 Ctrl）高亮就不该留着
    Connections {
        target: rootObj
        function onCtrlDownChanged() {
            if (!rootObj.ctrlDown && !rootObj.dragActive) {
                root.clearSel("left")
                root.clearSel("right")
            }
        }
    }

    // 取消拖拽（准备载荷途中松手）时：把列表滚 1px 再滚回原位，逼 ListView 重算可见范围。
    // 实测：这种"僵尸空白行"单靠重建 delegate 或单靠滚动都救不回来，
    // 必须"重建 + 滚一下"两个一起才能恢复，所以这里配合 Bridge 的 dragAborting 用
    property bool nudging: false     // 修复用的 1px 滚动期间不要切当前栏
    property real nudgeLeftY: 0
    property real nudgeRightY: 0
    Connections {
        target: rootObj
        function onDragNudge() {
            root.nudging = true
            root.nudgeLeftY = leftList.contentY
            root.nudgeRightY = rightList.contentY
            leftList.contentY = root.nudgeLeftY + 1
            rightList.contentY = root.nudgeRightY + 1
            nudgeBack.restart()
        }
    }
    Timer {
        id: nudgeBack
        interval: 90
        onTriggered: {
            leftList.contentY = root.nudgeLeftY
            rightList.contentY = root.nudgeRightY
            root.nudging = false
        }
    }
    StackLayout {
        anchors.fill: parent
        currentIndex: root.editorOpen ? 1 : 0

        // ---------- 浏览器 ----------
        ColumnLayout {
            id: browserView
            spacing: 0

            ToolBar {
                Material.background: root.Material.theme === Material.Dark ? "#252525" : "#ffffff"
                Layout.fillWidth: true
                RowLayout {
                    anchors.fill: parent
                    spacing: 4
                    Button {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/list-ul-alt-svgrepo-com_white.svg" : "file:svg/list-ul-alt-svgrepo-com.svg")
                        icon.width: 40
                        icon.height: 40
                        implicitWidth: 52
                        implicitHeight: 52
                        Material.background: "transparent"
                        onClicked: sidebarOpen = !sidebarOpen
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        MouseArea {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 26
                            onClicked: {
                                rootObj.copyToClipboard(rootObj.activePanel.path)
                                toastLabel.text = "已复制: " + rootObj.activePanel.path
                                toast.open()
                            }
                            onPressAndHold: pathInputDialog.open()
                            Label {
                                anchors.centerIn: parent
                                text: rootObj.activeName === "left" ? leftPanel.path : rightPanel.path
                                elide: Label.ElideMiddle
                                horizontalAlignment: Label.AlignHCenter
                                color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 16
                            text: rootObj.activeName === "left" ? leftPanel.stats : rightPanel.stats
                            font.pixelSize: 10
                            horizontalAlignment: Label.AlignHCenter
                            color: "#888"
                        }
                    }
                    Button {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/circle-dots-vertical-svgrepo-com_white.svg" : "file:svg/circle-dots-vertical-svgrepo-com.svg")
                        icon.width: 45
                        icon.height: 45
                        implicitWidth: 56
                        implicitHeight: 56
                        Material.background: "transparent"
                        onClicked: toolsOpen = !toolsOpen
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 1

                Frame {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 600
                    ColumnLayout {
                        anchors.fill: parent
                        Label {
                            text: leftPanel.path
                            color: root.Material.theme === Material.Dark ? "#aaa" : "#555"
                            font.pixelSize: 11
                            padding: 2
                        }
                        ListView {
                            id: leftList
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            model: leftPanel.entries
                            currentIndex: -1
                            ScrollBar.vertical: ScrollBar {}
                            // 复用 delegate：拖放后重建列表时不再销毁/重建每一项，避免整列表闪一下
                            reuseItems: true
                            onContentYChanged: if (!root.nudging) rootObj.setActive("left")
                            TapHandler { onTapped: { rootObj.setActive("left"); root.clearSel("left") } }
                            DropArea {
                                anchors.fill: parent
                                property string targetName: ""
                                // 落点规则：拖到某个**文件夹行**上 → 传进那个目录；拖到列表空白处 → 传进本栏当前目录。
                                // 浮标坐标在这里换算成窗口坐标（以前交给外面那个铺满整窗口的 DropArea 算，
                                // 但那个东西 keys 为空=接受一切拖放、又没有 onDropped，结果把拖放整个吃掉了：
                                // 拖进来指针显示"复制"，松手却什么都不发生）。
                                function updateTarget(drag) {
                                    var p = mapToItem(root.contentItem, drag.x, drag.y)
                                    root.dragPos = Qt.point(p.x, p.y)
                                    var nm = ""
                                    var idx = leftList.indexAt(drag.x, drag.y)
                                    if (idx >= 0 && idx < leftPanel.entries.length) {
                                        var e = leftPanel.entries[idx]
                                        if (e.isDir)
                                            nm = e.name
                                    }
                                    targetName = nm
                                    root.dropPanel = "left"
                                    root.dropTarget = nm
                                }
                                function clearTarget() {
                                    targetName = ""
                                    root.dropPanel = ""
                                    root.dropTarget = ""
                                }
                                onEntered: function(drag) { drag.accepted = drag.hasUrls; updateTarget(drag) }
                                onPositionChanged: function(drop) { updateTarget(drop) }
                                onExited: clearTarget()
                                onDropped: function(drop) {
                                    if (drop.hasUrls) {
                                        rootObj.setActive("left")
                                        rootObj.uploadDrop("left", drop.urls, targetName)
                                    }
                                    clearTarget()
                                }
                            }
                            delegate: ItemDelegate {
                                id: leftDel
                                width: ListView.view.width - 14
                                height: 44
                                background: Rectangle {
                                    radius: 4
                                    color: {
                                        var dark = root.Material.theme === Material.Dark
                                        // 从电脑拖文件进来时，高亮"松手会传进哪个目录"
                                        if (root.dropPanel === "left" && root.dropTarget === modelData.name)
                                            return dark ? "#2f5d3a" : "#c8f0d0"
                                        if (root.isSel("left", modelData.name))
                                            return dark ? "#2a4d69" : "#cfe4f7"
                                        if (leftDel.hovered)
                                            return dark ? "#333333" : "#f0f0f0"
                                        return "transparent"
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                                    onClicked: function(mouse) {
                                        if (mouse.button === Qt.LeftButton && root.dragJustEnded)
                                            return
                                        rootObj.setActive("left")
                                        if (mouse.button === Qt.RightButton) {
                                            if (modelData.name === "..")
                                                return              // 「..」是返回上级，不给右键菜单
                                            if (rowMenu.selBackup === null)   // 菜单开着时右键别处只是挪菜单，快照用第一次的
                                                rowMenu.selBackup = Object.assign({}, root.selMap("left"))
                                            rowMenu.used = false
                                            if (modelData.name !== ".." && !root.isSel("left", modelData.name))
                                                root.selectOnly("left", modelData.name)
                                            rowMenu.panelName = "left"
                                            rowMenu.entryName = modelData.name
                                            rowMenu.isDir = modelData.isDir
                                            rowMenu.mode = modelData.mode
                                            rowMenu.popup()
                                            return
                                        }
                                        if (modelData.name !== ".." && (mouse.modifiers & Qt.ControlModifier)) {
                                            root.toggleSel("left", modelData.name, true)
                                        } else {
                                            root.clearSel("left")
                                            leftPanel.saveScroll(leftList.contentY)
                                            leftPanel.activateRow(index)
                                        }
                                    }
                                }
                                DragHandler {
                                    acceptedButtons: Qt.LeftButton
                                    enabled: rootObj.ctrlDown && !rootObj.dragAborting
                                    onActiveChanged: {
                                        rootObj.setGestureActive(active)
                                        if (active && modelData.name !== "..") {
                                            rootObj.setActive("left")
                                            // 记住当前滚动位置：拖放结束后会重建 delegate，
                                            // 那会触发 onModelChanged 里的 contentY 还原，
                                            // 不先存一下的话列表会跳回上次保存的位置
                                            leftPanel.saveScroll(leftList.contentY)
                                            root.dragJustEnded = true
                                            dragResetTimer.restart()
                                            rootObj.startDrag("left", modelData.name)
                                        }
                                    }
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 8
                                    anchors.rightMargin: 12
                                    spacing: 6
                                    Item {
                                        Layout.preferredWidth: 28
                                        Layout.preferredHeight: 28
                                        Layout.alignment: Qt.AlignVCenter
                                        // 文件夹莫奈色背景
                                        Rectangle {
                                            anchors.fill: parent
                                            radius: 6
                                            visible: true
                                            color: {
                                                var n = modelData.name.toLowerCase()
                                                if (modelData.isDir) {
                                                    return rootObj.folderColor  // 文件夹：accent3_600，不透明
                                                } else if (n.endsWith(".mp3") || n.endsWith(".wav") || n.endsWith(".flac") || n.endsWith(".aac") || n.endsWith(".ogg") || n.endsWith(".m4a")) {
                                                    return "#d32f2f"  // 音频：深红
                                                } else if (n.endsWith(".zip") || n.endsWith(".rar") || n.endsWith(".7z") || n.endsWith(".tar") || n.endsWith(".gz")) {
                                                    return "#5d4037"  // 压缩包
                                                } else {
                                                    return "#1565c0"  // 普通文件深蓝
                                                }
                                            }
                                        }
                                        Image {
                                            anchors.centerIn: parent
                                            width: 18
                                            height: 18
                                            source: {
                                                var n = modelData.name.toLowerCase()
                                                var dark = root.Material.theme === Material.Dark
                                                var base = dark ? "_white" : ""
                                                // 所有图标都用白色，在彩色背景上更清楚
                                                var hasBg = true
                                                if (hasBg) base = "_white"
                                                if (modelData.isDir)
                                                    return "file:svg/folder-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".mp3") || n.endsWith(".wav") || n.endsWith(".flac") || n.endsWith(".ogg") || n.endsWith(".m4a") || n.endsWith(".aac"))
                                                    return "file:svg/music-note-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".log"))
                                                    return "file:svg/file-exclamation-alt-1-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".jpg") || n.endsWith(".jpeg") || n.endsWith(".png") || n.endsWith(".gif") || n.endsWith(".webp") || n.endsWith(".bmp"))
                                                    return "file:svg/folder-image-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".zip") || n.endsWith(".rar") || n.endsWith(".7z") || n.endsWith(".tar") || n.endsWith(".gz"))
                                                    return "file:svg/folder-arrow-down-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".rc") || n.endsWith(".sh") || n.endsWith(".shell"))
                                                    return "file:svg/file-code-svgrepo-com" + base + ".svg"
                                                return "file:svg/memo-svgrepo-com" + base + ".svg"
                                            }
                                            fillMode: Image.PreserveAspectFit
                                        }
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 0
                                        Label {
                                            text: modelData.name
                                            Layout.fillWidth: true
                                            elide: Label.ElideRight
                                            color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                                        }
                                        Label {
                                            text: modelData.mtime
                                            Layout.fillWidth: true
                                            color: "#888"
                                            font.pixelSize: 10
                                        }
                                    }
                                    Label {
                                        text: modelData.mode
                                        color: root.Material.theme === Material.Dark ? "#6fd3c4" : "#2a9d8f"
                                        Layout.preferredWidth: 75
                                        font.pixelSize: 10
                                    }
                                    Label {
                                        text: modelData.size
                                        color: root.Material.theme === Material.Dark ? "#d4c77a" : "#b08900"
                                        Layout.preferredWidth: 55
                                        horizontalAlignment: Text.AlignRight
                                        font.pixelSize: 10
                                    }
                                }
                            }
                            onModelChanged: leftList.contentY = leftPanel.restoreScroll()
                        }
                    }
                }

                Frame {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 600
                    ColumnLayout {
                        anchors.fill: parent
                        Label {
                            text: rightPanel.path
                            color: root.Material.theme === Material.Dark ? "#aaa" : "#555"
                            font.pixelSize: 11
                            padding: 2
                        }
                        ListView {
                            id: rightList
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            model: rightPanel.entries
                            currentIndex: -1
                            ScrollBar.vertical: ScrollBar {}
                            // 复用 delegate：拖放后重建列表时不再销毁/重建每一项，避免整列表闪一下
                            reuseItems: true
                            onContentYChanged: if (!root.nudging) rootObj.setActive("right")
                            TapHandler { onTapped: { rootObj.setActive("right"); root.clearSel("right") } }
                            DropArea {
                                anchors.fill: parent
                                property string targetName: ""
                                // 同左栏：拖到文件夹行 → 进那个目录；拖到空白 → 进本栏当前目录
                                function updateTarget(drag) {
                                    var p = mapToItem(root.contentItem, drag.x, drag.y)
                                    root.dragPos = Qt.point(p.x, p.y)
                                    var nm = ""
                                    var idx = rightList.indexAt(drag.x, drag.y)
                                    if (idx >= 0 && idx < rightPanel.entries.length) {
                                        var e = rightPanel.entries[idx]
                                        if (e.isDir)
                                            nm = e.name
                                    }
                                    targetName = nm
                                    root.dropPanel = "right"
                                    root.dropTarget = nm
                                }
                                function clearTarget() {
                                    targetName = ""
                                    root.dropPanel = ""
                                    root.dropTarget = ""
                                }
                                onEntered: function(drag) { drag.accepted = drag.hasUrls; updateTarget(drag) }
                                onPositionChanged: function(drop) { updateTarget(drop) }
                                onExited: clearTarget()
                                onDropped: function(drop) {
                                    if (drop.hasUrls) {
                                        rootObj.setActive("right")
                                        rootObj.uploadDrop("right", drop.urls, targetName)
                                    }
                                    clearTarget()
                                }
                            }
                            delegate: ItemDelegate {
                                id: rightDel
                                width: ListView.view.width - 14
                                height: 44
                                background: Rectangle {
                                    radius: 4
                                    color: {
                                        var dark = root.Material.theme === Material.Dark
                                        // 从电脑拖文件进来时，高亮"松手会传进哪个目录"
                                        if (root.dropPanel === "right" && root.dropTarget === modelData.name)
                                            return dark ? "#2f5d3a" : "#c8f0d0"
                                        if (root.isSel("right", modelData.name))
                                            return dark ? "#2a4d69" : "#cfe4f7"
                                        if (rightDel.hovered)
                                            return dark ? "#333333" : "#f0f0f0"
                                        return "transparent"
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                                    onClicked: function(mouse) {
                                        if (mouse.button === Qt.LeftButton && root.dragJustEnded)
                                            return
                                        rootObj.setActive("right")
                                        if (mouse.button === Qt.RightButton) {
                                            if (modelData.name === "..")
                                                return              // 「..」是返回上级，不给右键菜单
                                            if (rowMenu.selBackup === null)   // 菜单开着时右键别处只是挪菜单，快照用第一次的
                                                rowMenu.selBackup = Object.assign({}, root.selMap("right"))
                                            rowMenu.used = false
                                            if (modelData.name !== ".." && !root.isSel("right", modelData.name))
                                                root.selectOnly("right", modelData.name)
                                            rowMenu.panelName = "right"
                                            rowMenu.entryName = modelData.name
                                            rowMenu.isDir = modelData.isDir
                                            rowMenu.mode = modelData.mode
                                            rowMenu.popup()
                                            return
                                        }
                                        if (modelData.name !== ".." && (mouse.modifiers & Qt.ControlModifier)) {
                                            root.toggleSel("right", modelData.name, true)
                                        } else {
                                            root.clearSel("right")
                                            rightPanel.saveScroll(rightList.contentY)
                                            rightPanel.activateRow(index)
                                        }
                                    }
                                }
                                DragHandler {
                                    acceptedButtons: Qt.LeftButton
                                    enabled: rootObj.ctrlDown && !rootObj.dragAborting
                                    onActiveChanged: {
                                        rootObj.setGestureActive(active)
                                        if (active && modelData.name !== "..") {
                                            rootObj.setActive("right")
                                            // 同左侧：先存滚动位置，免得拖放后重建 delegate 时跳走
                                            rightPanel.saveScroll(rightList.contentY)
                                            root.dragJustEnded = true
                                            dragResetTimer.restart()
                                            rootObj.startDrag("right", modelData.name)
                                        }
                                    }
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 8
                                    anchors.rightMargin: 12
                                    spacing: 6
                                    Item {
                                        Layout.preferredWidth: 28
                                        Layout.preferredHeight: 28
                                        Layout.alignment: Qt.AlignVCenter
                                        // 文件夹莫奈色背景
                                        Rectangle {
                                            anchors.fill: parent
                                            radius: 6
                                            visible: true
                                            color: {
                                                var n = modelData.name.toLowerCase()
                                                if (modelData.isDir) {
                                                    return rootObj.folderColor  // 文件夹：accent3_600，不透明
                                                } else if (n.endsWith(".mp3") || n.endsWith(".wav") || n.endsWith(".flac") || n.endsWith(".aac") || n.endsWith(".ogg") || n.endsWith(".m4a")) {
                                                    return "#d32f2f"  // 音频：深红
                                                } else if (n.endsWith(".zip") || n.endsWith(".rar") || n.endsWith(".7z") || n.endsWith(".tar") || n.endsWith(".gz")) {
                                                    return "#5d4037"  // 压缩包
                                                } else {
                                                    return "#1565c0"  // 普通文件深蓝
                                                }
                                            }
                                        }
                                        Image {
                                            anchors.centerIn: parent
                                            width: 18
                                            height: 18
                                            source: {
                                                var n = modelData.name.toLowerCase()
                                                var dark = root.Material.theme === Material.Dark
                                                var base = dark ? "_white" : ""
                                                // 所有图标都用白色，在彩色背景上更清楚
                                                var hasBg = true
                                                if (hasBg) base = "_white"
                                                if (modelData.isDir)
                                                    return "file:svg/folder-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".mp3") || n.endsWith(".wav") || n.endsWith(".flac") || n.endsWith(".ogg") || n.endsWith(".m4a") || n.endsWith(".aac"))
                                                    return "file:svg/music-note-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".log"))
                                                    return "file:svg/file-exclamation-alt-1-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".jpg") || n.endsWith(".jpeg") || n.endsWith(".png") || n.endsWith(".gif") || n.endsWith(".webp") || n.endsWith(".bmp"))
                                                    return "file:svg/folder-image-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".zip") || n.endsWith(".rar") || n.endsWith(".7z") || n.endsWith(".tar") || n.endsWith(".gz"))
                                                    return "file:svg/folder-arrow-down-svgrepo-com" + base + ".svg"
                                                if (n.endsWith(".rc") || n.endsWith(".sh") || n.endsWith(".shell"))
                                                    return "file:svg/file-code-svgrepo-com" + base + ".svg"
                                                return "file:svg/memo-svgrepo-com" + base + ".svg"
                                            }
                                            fillMode: Image.PreserveAspectFit
                                        }
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 0
                                        Label {
                                            text: modelData.name
                                            Layout.fillWidth: true
                                            elide: Label.ElideRight
                                            color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                                        }
                                        Label {
                                            text: modelData.mtime
                                            Layout.fillWidth: true
                                            color: "#888"
                                            font.pixelSize: 10
                                        }
                                    }
                                    Label {
                                        text: modelData.mode
                                        color: root.Material.theme === Material.Dark ? "#6fd3c4" : "#2a9d8f"
                                        Layout.preferredWidth: 75
                                        font.pixelSize: 10
                                    }
                                    Label {
                                        text: modelData.size
                                        color: root.Material.theme === Material.Dark ? "#d4c77a" : "#b08900"
                                        Layout.preferredWidth: 55
                                        horizontalAlignment: Text.AlignRight
                                        font.pixelSize: 10
                                    }
                                }
                            }
                            onModelChanged: rightList.contentY = rightPanel.restoreScroll()
                        }
                    }
                }
            }

            ToolBar {
                id: dockBar
                Material.background: root.Material.theme === Material.Dark ? "#252525" : "#ffffff"
                Layout.fillWidth: true
                // 在这条工具条上向上滑 → 打开书签面板。
                // 手势由 Python 侧轮询物理鼠标状态来判定（见 qml_model.py 的 _checkDockSwipe），
                // 这里只负责把工具条的屏幕矩形上报给它。
                //
                // 为什么不用 QML 的 DragHandler：原来用它，结果一旦真的拖动过一次，Qt Quick 就把
                // 这个指针点的事件一直投递给 ToolBar item 自己（Qt 事件日志里 who=ToolBar 而不是
                // who=Button），工具条上的 5 个按钮从此收不到按下事件，而且不会自恢复 ——
                // 这就是"点一次创建没反应、有时候得重启 App 才好"的真凶。
                function reportRect() {
                    var p = mapToGlobal(0, 0)
                    rootObj.setDockRect(Math.round(p.x), Math.round(p.y),
                                        Math.round(width), Math.round(height))
                }
                Component.onCompleted: Qt.callLater(reportRect)
                onWidthChanged: Qt.callLater(reportRect)
                onHeightChanged: Qt.callLater(reportRect)
                Connections {
                    target: rootObj
                    function onDockSwipeUp() { bookmarksOpen = true }
                }
                RowLayout {
                    anchors.centerIn: parent
                    spacing: 8
                    Button {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/arrow-square-left-svgrepo-com_white.svg" : "file:svg/arrow-square-left-svgrepo-com.svg")
                        icon.width: 20
                        icon.height: 20
                        // 点击区域要给足：以前只有图标那么大，稍微点偏一点就没反应
                        implicitWidth: 48
                        implicitHeight: 44
                        enabled: rootObj.activePanel.canGoBack
                        onClicked: { rootObj.activePanel.saveScroll(rootObj.activeName === "left" ? leftList.contentY : rightList.contentY); rootObj.activePanel.back() }
                    }
                    Button {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/arrow-square-right-svgrepo-com_white.svg" : "file:svg/arrow-square-right-svgrepo-com.svg")
                        icon.width: 20
                        icon.height: 20
                        implicitWidth: 48
                        implicitHeight: 44
                        enabled: rootObj.activePanel.canGoForward
                        onClicked: { rootObj.activePanel.saveScroll(rootObj.activeName === "left" ? leftList.contentY : rightList.contentY); rootObj.activePanel.forward() }
                    }
                    Button {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/plus-svgrepo-com_white.svg" : "file:svg/plus-svgrepo-com.svg")
                        icon.width: 20
                        icon.height: 20
                        implicitWidth: 48
                        implicitHeight: 44
                        onClicked: newDialog.open()
                    }
                    Button {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/code-compare-svgrepo-com_white.svg" : "file:svg/code-compare-svgrepo-com.svg")
                        icon.width: 20
                        icon.height: 20
                        implicitWidth: 48
                        implicitHeight: 44
                        enabled: leftPanel.path !== rightPanel.path
                        onClicked: rootObj.syncOther()
                    }
                    Button {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/arrow-sm-up-svgrepo-com_white.svg" : "file:svg/arrow-sm-up-svgrepo-com.svg")
                        icon.width: 20
                        icon.height: 20
                        implicitWidth: 48
                        implicitHeight: 44
                        enabled: rootObj.activePanel.canGoUp
                        onClicked: { rootObj.activePanel.saveScroll(rootObj.activeName === "left" ? leftList.contentY : rightList.contentY); rootObj.activePanel.up() }
                    }
                }
            }
        }

        // ---------- 编辑器 ----------
        ColumnLayout {
            id: editorView
            spacing: 0
            Label {
                Layout.fillWidth: true
                text: editPath + (root.editTruncated ? "（文件较大，只读预览前 400KB）" : "")
                padding: 8
                color: root.Material.theme === Material.Dark ? "#aaa" : "#555"
                elide: Label.ElideMiddle
            }
            TextArea {
                id: editArea
                Layout.fillWidth: true
                Layout.fillHeight: true
                text: editContent
                textFormat: TextEdit.PlainText
                readOnly: root.editTruncated
                wrapMode: editContent.length > 20000 ? TextEdit.NoWrap : TextEdit.WrapAtWordBoundaryOrAnywhere
            }
            ToolBar {
                Material.background: root.Material.theme === Material.Dark ? "#252525" : "#ffffff"
                Layout.fillWidth: true
                RowLayout {
                    anchors.centerIn: parent
                    spacing: 8
                    ToolButton {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/arrow-square-left-svgrepo-com_white.svg" : "file:svg/arrow-square-left-svgrepo-com.svg")
                        icon.width: 20
                        icon.height: 20
                        implicitWidth: 48
                        implicitHeight: 44
                        onClicked: root.editorOpen = false
                    }
                    ToolButton {
                        icon.source: (root.Material.theme === Material.Dark ? "file:svg/badge-check-svgrepo-com_white.svg" : "file:svg/badge-check-svgrepo-com.svg")
                        icon.width: 20
                        icon.height: 20
                        implicitWidth: 48
                        implicitHeight: 44
                        onClicked: rootObj.saveFile(editPath, editArea.text)
                    }
                }
            }
        }
    }

    // ---------- 拖拽浮标（跟随鼠标，仿资源管理器拖动效果） ----------
    // 注意：这里**不能**再放一个铺满整窗口的 DropArea 来跟踪坐标 —— 它 keys 为空会接受一切拖放、
    // 又没有 onDropped，会把"从电脑拖文件进来"整个吃掉（指针显示"复制"、松手无反应）。
    // 坐标跟踪已经挪到左右两栏的 DropArea 里（见它们的 updateTarget）。
    Rectangle {
        id: dragGhost
        visible: rootObj.dragActive
        x: root.dragPos.x + 14
        y: root.dragPos.y + 16
        width: Math.min(320, dragGhostLabel.implicitWidth + 58)
        height: 40
        radius: 8
        color: root.Material.theme === Material.Dark ? "#2d2d2d" : "#ffffff"
        border.color: root.Material.theme === Material.Dark ? "#555555" : "#bbbbbb"
        opacity: 0.92
        z: 999
        Row {
            anchors.centerIn: parent
            spacing: 8
            Image {
                anchors.verticalCenter: parent.verticalCenter
                width: 22; height: 22
                source: {
                    var dark = root.Material.theme === Material.Dark
                    var base = dark ? "_white" : ""
                    return "file:svg/memo-svgrepo-com" + base + ".svg"
                }
                fillMode: Image.PreserveAspectFit
            }
            Label {
                id: dragGhostLabel
                anchors.verticalCenter: parent.verticalCenter
                text: rootObj.dragLabel
                elide: Label.ElideMiddle
                color: root.Material.theme === Material.Dark ? "#eee" : "#111"
            }
        }
    }

    // ---------- 图片查看（卡片弹窗） ----------
    Rectangle {
        id: imageScrim
        anchors.fill: parent
        color: root.Material.theme === Material.Dark ? "#a0000000" : "#a0ffffff"
        visible: false
        z: 20
        MouseArea {
            anchors.fill: parent
            // 点卡片外的遮罩区域关闭
            onPressed: function(mouse) {
                var p = mapToItem(imageCard, mouse.x, mouse.y)
                if (p.x < 0 || p.y < 0 || p.x > imageCard.width || p.y > imageCard.height)
                    imageScrim.visible = false
                mouse.accepted = true
            }
        }
        // 拦截所有滚轮事件，防止穿透到下层列表
        WheelHandler {
            onWheel: function(wheel) {
                wheel.accepted = true
            }
        }
        Rectangle {
            id: imageCard
            anchors.centerIn: parent
            width: Math.min(parent.width - 160, 900)
            height: Math.min(parent.height - 160, 600)
            radius: 12
            border.width: 1
            border.color: root.Material.theme === Material.Dark ? "#3a3a3a" : "#d0d0d0"
            color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#ffffff"

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 1
                spacing: 0
                Rectangle {
                    Layout.fillWidth: true
                    Layout.topMargin: imageCard.radius - 2
                    height: 48
                    color: "transparent"
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.bottomMargin: 8
                        spacing: 8
                        ToolButton {
                            icon.source: (root.Material.theme === Material.Dark ? "file:svg/arrow-square-left-svgrepo-com_white.svg" : "file:svg/arrow-square-left-svgrepo-com.svg")
                            icon.width: 25
                            icon.height: 25
                            onClicked: imageScrim.visible = false
                        }
                        Item { Layout.fillWidth: true }
                        Label {
                            text: Math.round(imageArea.imgScale * 100) + "%  ·  Ctrl+滚轮缩放 / 双击还原"
                            color: root.Material.theme === Material.Dark ? "#999999" : "#555555"
                            font.pixelSize: 11
                            rightPadding: 12
                        }
                    }
                }
                Rectangle {
                    id: imageArea
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.bottomMargin: imageCard.radius - 2
                    Layout.leftMargin: imageCard.radius - 2
                    Layout.rightMargin: imageCard.radius - 2
                    color: root.Material.theme === Material.Dark ? "#141414" : "#f5f5f5"
                    radius: 10
                    clip: true
                    property real imgScale: 1.0
                    Image {
                        id: img
                        // offX/offY 是平移偏移；缩放围绕鼠标指针：保持指针下的图像点不动
                        property real offX: 0
                        property real offY: 0
                        width: parent.width
                        height: parent.height
                        x: offX
                        y: offY
                        source: imageSource
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        cache: false
                        scale: imageArea.imgScale
                        transformOrigin: Item.TopLeft
                    }
                    WheelHandler {
                        acceptedModifiers: Qt.ControlModifier
                        onWheel: function(wheel) {
                            var factor = wheel.angleDelta.y > 0 ? 1.15 : 1 / 1.15
                            var oldS = imageArea.imgScale
                            var newS = Math.max(0.1, Math.min(20, oldS * factor))
                            var k = newS / oldS
                            // 指针相对图像的位置，缩放后仍在指针下：off += p * (1 - k)
                            img.offX += (wheel.x - img.x) * (1 - k)
                            img.offY += (wheel.y - img.y) * (1 - k)
                            imageArea.imgScale = newS
                        }
                    }
                    TapHandler {
                        acceptedDevices: PointerDevice.Mouse
                        onDoubleTapped: {
                            imageArea.imgScale = 1.0
                            img.offX = 0
                            img.offY = 0
                        }
                    }
                }
            }
        }
    }

    // 监听路径变化，自动记录历史
    Connections {
        target: leftPanel
        function onChanged() {
            rootObj.addHistory(leftPanel.path)
        }
    }
    Connections {
        target: rightPanel
        function onChanged() {
            rootObj.addHistory(rightPanel.path)
        }
    }
    // 监听关闭书签请求
    Connections {
        target: rootObj
        function onCloseBookmarksRequested() {
            root.bookmarksOpen = false
        }
    }

    // ============ 侧边设置栏 ============
    Rectangle {
        id: sidebarScrim
        anchors.fill: parent
        color: "#80000000"
        visible: sidebarOpen
        z: 10
        MouseArea { anchors.fill: parent; onClicked: sidebarOpen = false }
        Rectangle {
            id: sidebar
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 280
            color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#f5f5f5"
            z: 11
            MouseArea { anchors.fill: parent }  // 拦截点击，防止穿透到scrim
            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                // 顶部栏：标题 + root状态 + 主题切换
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 64
                    color: root.Material.theme === Material.Dark ? "#252525" : "#ffffff"
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 16
                        anchors.rightMargin: 8
                        spacing: 8
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Label {
                                text: "Android Root Browser"
                                font.bold: true
                                font.pixelSize: 14
                                color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                            }
                            Label {
                                text: rootObj.deviceInfo()
                                font.pixelSize: 10
                                color: "#4caf50"
                            }
                        }
                        Button {
                            icon.source: rootObj.theme === "dark"
                                ? "file:svg/moon-alt-svgrepo-com_white.svg"
                                : "file:svg/sunlight-svgrepo-com.svg"
                            icon.width: 35
                            icon.height: 35
                            implicitWidth: 56
                            implicitHeight: 56
                            Material.background: "transparent"
                            onClicked: rootObj.setTheme(rootObj.theme === "dark" ? "light" : "dark")
                        }
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.leftMargin: 16
                    Layout.rightMargin: 16
                    Layout.topMargin: 16
                    spacing: 16

                    // 存储状态 - 左图标右内容
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        // 左边图标
                        Rectangle {
                            width: 28
                            height: 28
                            radius: 14
                            color: rootObj.folderColor
                            Layout.alignment: Qt.AlignVCenter
                            Image {
                                anchors.centerIn: parent
                                width: 15
                                height: 15
                                source: "file:svg/browser-svgrepo-com_white.svg"
                            }
                        }
                        // 右边内容列
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Label {
                                text: "存储状态"
                                color: "#888"
                                font.pixelSize: 11
                            }
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 6
                                radius: 3
                                color: rootObj.progressTrackColor
                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.top: parent.top
                                    anchors.bottom: parent.bottom
                                    radius: 3
                                    width: parent.width * Math.min(1, Math.max(0, rootObj.memPercent / 100))
                                    color: rootObj.monetColor
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 4
                                Label {
                                    text: rootObj.memPercent.toFixed(0) + "% 已用"
                                    color: root.Material.theme === Material.Dark ? "#ccc" : "#333"
                                    font.pixelSize: 11
                            }
                            Item { Layout.fillWidth: true }
                            Label {
                                text: (rootObj.memAvailable / 1024 / 1024 / 1024).toFixed(1) + "G 可用 / " + (rootObj.memTotal / 1024 / 1024 / 1024).toFixed(1) + "G"
                                color: "#888"
                                font.pixelSize: 10
                            }
                        }
                    }
                    } // 存储状态 RowLayout 闭合

                    // 莫奈颜色选择（暂时隐藏）
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        visible: false  // 暂时隐藏，不删除
                        Label {
                            text: {
                                var idx = root.selectedMonetIndex
                                var family = ""
                                var tone = ""
                                if (idx < 5) {
                                    family = "红色系（主色）"
                                    tone = "深浅" + (idx + 1) + "/5"
                                } else if (idx < 10) {
                                    family = "橙色系（次色）"
                                    tone = "深浅" + (idx - 5 + 1) + "/5"
                                } else if (idx < 15) {
                                    family = "紫色系（第三色）"
                                    tone = "深浅" + (idx - 10 + 1) + "/5"
                                } else {
                                    family = "绿色系（互补色）"
                                    tone = "深浅" + (idx - 15 + 1) + "/5"
                                }
                                return "当前选择: " + family + " · " + tone + " · " + rootObj.monetColor
                            }
                            color: "#888"
                            font.pixelSize: 10
                        }
                        GridLayout {
                            Layout.fillWidth: true
                            columns: 10
                            rowSpacing: 8
                            columnSpacing: 8
                            Repeater {
                                model: rootObj.monetColors
                                Rectangle {
                                    width: 28
                                    height: 28
                                    radius: 6
                                    color: modelData
                                    border.width: root.selectedMonetIndex === index ? 2 : 0
                                    border.color: "#fff"
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: {
                                            root.selectedMonetIndex = index
                                            rootObj.setMonetColor(modelData)
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // MCP Server - 折叠抽屉
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0

                        // 抽屉标题栏
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 40
                            color: "transparent"
                            RowLayout {
                                anchors.fill: parent
                                spacing: 6
                                // 图标背景 - 圆形，向下偏移
                                Item {
                                    width: 28
                                    height: 28
                                    y: 3
                                    Rectangle {
                                        anchors.fill: parent
                                        radius: 14
                                        color: rootObj.folderColor
                                        Image {
                                            anchors.centerIn: parent
                                            width: 15
                                            height: 15
                                            source: "file:svg/cloud-svgrepo-com_white.svg"
                                        }
                                    }
                                }
                                Label {
                                    text: "网络"
                                    color: "#888"
                                    font.pixelSize: 11
                                    Layout.fillWidth: true
                                }
                                // 状态小圆点
                                Rectangle {
                                    width: 8
                                    height: 8
                                    radius: 4
                                    color: rootObj.mcpRunning ? "#4caf50" : "#888"
                                }
                            // 展开/收起箭头 - 放最右边
                            Image {
                                Layout.preferredWidth: 22
                                Layout.preferredHeight: 22
                                source: networkExpanded
                                    ? (root.Material.theme === Material.Dark ? "file:svg/chevron-down-svgrepo-com_white.svg" : "file:svg/chevron-down-svgrepo-com.svg")
                                    : (root.Material.theme === Material.Dark ? "file:svg/chevron-up-svgrepo-com_white.svg" : "file:svg/chevron-up-svgrepo-com.svg")
                                fillMode: Image.PreserveAspectFit
                            }
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: networkExpanded = !networkExpanded
                            }
                        }

                        // 抽屉内容
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.margins: 8
                            Layout.topMargin: 4
                            spacing: 8
                            visible: networkExpanded

                            // 状态行
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Label {
                                    text: rootObj.mcpRunning ? "运行中（端口 " + rootObj.mcpPort + "）" : "未启动"
                                    color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                                    font.pixelSize: 12
                                }
                            }
                            // 地址行 - 可点击复制
                            MouseArea {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 32
                                onClicked: {
                                    rootObj.copyToClipboard(rootObj.mcpUrl)
                                    toastLabel.text = "已复制 SSE 地址"
                                    toast.open()
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    spacing: 6
                                    Label {
                                        text: "SSE 地址（点击复制）"
                                        color: "#888"
                                        font.pixelSize: 10
                                    }
                                    Label {
                                        text: rootObj.mcpUrl
                                        color: root.Material.theme === Material.Dark ? "#6fd3c4" : "#00796b"
                                        font.pixelSize: 10
                                    }
                                }
                            }
                            // 启动/停止按钮
                            Rectangle {
                                id: mcpBtn
                                Layout.fillWidth: true
                                height: 40
                                color: "transparent"
                                MouseArea {
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    onContainsMouseChanged: {
                                        mcpBtn.color = containsMouse ? (root.Material.theme === Material.Dark ? "#333" : "#e0e0e0") : "transparent"
                                    }
                                    onClicked: rootObj.toggleMcp()
                                }
                                Label {
                                    anchors.centerIn: parent
                                    text: rootObj.mcpRunning ? "停止 MCP Server" : "启动 MCP Server"
                                    color: root.Material.theme === Material.Dark ? "#eee" : "#333"
                                    font.pixelSize: 14
                                }
                            }
                        }
                    }

                    // 致谢人员按钮
                    Rectangle {
                        id: aboutBtn
                        Layout.fillWidth: true
                        Layout.leftMargin: -12
                        Layout.rightMargin: -12
                        height: 40
                        color: "transparent"
                        MouseArea {
                            anchors.fill: parent
                            hoverEnabled: true
                            onContainsMouseChanged: {
                                aboutBtn.color = containsMouse ? (root.Material.theme === Material.Dark ? "#333" : "#e0e0e0") : "transparent"
                            }
                            onClicked: aboutOpen = true
                        }
                        // 图标背景 - 圆形
                        Rectangle {
                            anchors.left: parent.left
                            anchors.leftMargin: 16
                            anchors.verticalCenter: parent.verticalCenter
                            width: 24
                            height: 24
                            radius: 12
                            color: rootObj.folderColor
                            Image {
                                anchors.centerIn: parent
                                width: 16
                                height: 16
                                source: "file:svg/users-svgrepo-com_white.svg"
                            }
                        }
                        Label {
                            anchors.left: parent.left
                            anchors.leftMargin: 52  // 图标24 + margin16 + 间距12 = 52
                            anchors.verticalCenter: parent.verticalCenter
                            text: "致谢人员"
                            color: root.Material.theme === Material.Dark ? "#eee" : "#333"
                            font.pixelSize: 14
                        }
                    }

                    Item { Layout.fillHeight: true }
                    Label { text: "双栏文件浏览器 · adb root"; color: "#666"; font.pixelSize: 10 }
                }
            }
        }
    }

    // ============ 设备未连接提示页 ============
    Rectangle {
        anchors.fill: parent
        visible: !rootObj.deviceConnected
        z: 100
        color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#f5f5f5"
        ColumnLayout {
            anchors.centerIn: parent
            spacing: 24
            // 图标
            Rectangle {
                Layout.alignment: Qt.AlignHCenter
                width: 80
                height: 80
                radius: 40
                color: root.Material.theme === Material.Dark ? "#333" : "#e0e0e0"
                Label {
                    anchors.centerIn: parent
                    text: "USB"
                    font.pixelSize: 24
                    font.bold: true
                    color: "#6fd3c4"
                }
            }
            Label {
                Layout.alignment: Qt.AlignHCenter
                text: "设备已断开"
                font.pixelSize: 20
                font.bold: true
                color: root.Material.theme === Material.Dark ? "#eee" : "#111"
            }
            Label {
                Layout.alignment: Qt.AlignHCenter
                text: "USB 已拔出\n重新插入后自动恢复"
                color: "#888"
                font.pixelSize: 14
                horizontalAlignment: Label.AlignHCenter
            }
            // 加载动画点
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: 8
                Repeater {
                    model: 3
                    Rectangle {
                        width: 10
                        height: 10
                        radius: 5
                        color: "#6fd3c4"
                        opacity: 0.3
                        property int dotIndex: index
                        SequentialAnimation on opacity {
                            loops: Animation.Infinite
                            PauseAnimation { duration: dotIndex * 400 }
                            NumberAnimation { to: 1.0; duration: 400 }
                            NumberAnimation { to: 0.3; duration: 400 }
                        }
                    }
                }
            }
        }
    }

    // 底部 dock 栏上滑打开书签的手势已经搬到 dock 工具条自身上面（见 browserView 里的 dockBar）。
    // 原来这里压了一条 30px 高的 MouseArea/Item：它会把窗口底边的点击全吃掉，
    // 而底部工具条的按钮正好压在它上面 —— 实测按钮 64x52 只有最上面 18px 能点中，
    // 表现就是"dock 按钮有时候点了没反应"。任何覆盖层都别放这儿。

    // ============ 书签面板（从底部滑出）============
    Rectangle {
        id: bookmarksScrim
        anchors.fill: parent
        color: "#80000000"
        visible: bookmarksOpen
        z: 20
        // 拦截滚轮事件，不让传到下面的浏览页
        WheelHandler {}
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onClicked: function(mouse) {
                // 只有左键点击遮罩才关闭，右键不关闭
                if (mouse.button === Qt.LeftButton) {
                    bookmarksOpen = false
                }
            }
        }
        Rectangle {
            id: bookmarksPanel
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 400
            color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#f5f5f5"
            border.width: 1
            border.color: root.Material.theme === Material.Dark ? "#444" : "#ddd"

            // 入场动画 - 从底部滑入
            Behavior on y {
                NumberAnimation { duration: 200; easing.type: Easing.OutCubic }
            }
            y: bookmarksOpen ? parent.height - height : parent.height

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 12

                // 标题栏
                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        text: "书签"
                        font.pixelSize: 16
                        font.bold: true
                        color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        text: "新建分组"
                        onClicked: {
                            newGroupOnlyField.text = ""
                            newGroupOnlyDialog.open()
                        }
                    }
                    Button {
                        text: "添加当前"
                        onClicked: {
                            var path = rootObj.activePanel.path
                            var name = path.split("/").pop() || "/"
                            var group = currentBookmarkGroup === "全部" ? "默认" : currentBookmarkGroup
                            rootObj.addBookmark(path, name, "", group)
                        }
                    }
                    Button {
                        text: "关闭"
                        onClicked: bookmarksOpen = false
                    }
                }

                // 分组按钮行
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    // "历史" 按钮
                    Rectangle {
                        width: historyBtnLabel.implicitWidth + 16
                        height: 28
                        radius: 14
                        color: currentBookmarkGroup === "历史" ? rootObj.monetColor : (root.Material.theme === Material.Dark ? "#333" : "#e0e0e0")
                        Label {
                            id: historyBtnLabel
                            anchors.centerIn: parent
                            text: "历史"
                            color: currentBookmarkGroup === "历史" ? "#fff" : (root.Material.theme === Material.Dark ? "#eee" : "#333")
                            font.pixelSize: 12
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: currentBookmarkGroup = "历史"
                        }
                    }
                    // "全部" 按钮
                    Rectangle {
                        width: groupButton.implicitWidth + 16
                        height: 28
                        radius: 14
                        color: currentBookmarkGroup === "全部" ? rootObj.monetColor : (root.Material.theme === Material.Dark ? "#333" : "#e0e0e0")
                        Label {
                            id: groupButton
                            anchors.centerIn: parent
                            text: "全部"
                            color: currentBookmarkGroup === "全部" ? "#fff" : (root.Material.theme === Material.Dark ? "#eee" : "#333")
                            font.pixelSize: 12
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: currentBookmarkGroup = "全部"
                        }
                    }
                    // 动态生成分组按钮
                    Repeater {
                        model: rootObj.bookmarkGroups
                        Rectangle {
                            width: groupBtnLabel.implicitWidth + 16
                            height: 28
                            radius: 14
                            color: currentBookmarkGroup === modelData ? rootObj.monetColor : (root.Material.theme === Material.Dark ? "#333" : "#e0e0e0")
                            Label {
                                id: groupBtnLabel
                                anchors.centerIn: parent
                                text: modelData
                                color: currentBookmarkGroup === modelData ? "#fff" : (root.Material.theme === Material.Dark ? "#eee" : "#333")
                                font.pixelSize: 12
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: currentBookmarkGroup = modelData
                            }
                        }
                    }
                }

                // 书签列表 - 按分组筛选，过滤掉空分组占位项
                ListView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: {
                        // 历史分组显示历史记录
                        if (currentBookmarkGroup === "历史") return rootObj.history
                        var all = rootObj.bookmarks.filter((b) => b.path !== "")
                        if (currentBookmarkGroup === "全部") return all
                        return all.filter((b) => b.group === currentBookmarkGroup)
                    }
                    spacing: 4
                    delegate: ItemDelegate {
                        width: ListView.view.width - 8
                        height: 50
                        MouseArea {
                            anchors.fill: parent
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            onClicked: function(mouse) {
                                if (mouse.button === Qt.RightButton) {
                                    bookmarkMenu.currentPath = modelData.path
                                    bookmarkMenu.popup()
                                } else {
                                    rootObj.gotoBookmarkByPath(modelData.path)
                                }
                            }
                        }
                        RowLayout {
                            anchors.fill: parent
                            spacing: 8
                            Image {
                                source: root.Material.theme === Material.Dark
                                    ? "file:svg/file-horizontal-svgrepo-com_white.svg"
                                    : "file:svg/file-horizontal-svgrepo-com.svg"
                                sourceSize.width: 24
                                sourceSize.height: 24
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Label {
                                    text: modelData.name
                                    color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                                    elide: Label.ElideRight
                                    Layout.fillWidth: true
                                }
                                Label {
                                    text: modelData.note || modelData.path
                                    color: "#888"
                                    font.pixelSize: 10
                                    elide: Label.ElideRight
                                    Layout.fillWidth: true
                                }
                            }
                            Label {
                                text: modelData.group
                                color: "#6fd3c4"
                                font.pixelSize: 10
                            }
                        }
                    }
                    Text {
                        anchors.centerIn: parent
                        text: "暂无书签"
                        color: "#888"
                        visible: rootObj.bookmarks.length === 0
                    }
                }

                Label {
                    text: "提示：右键书签编辑备注/移动分组/删除"
                    color: "#888"
                    font.pixelSize: 10
                }
            }
        }
    }
    Rectangle {
        id: toolsScrim
        anchors.fill: parent
        color: "#80000000"
        visible: toolsOpen
        z: 10
        MouseArea { anchors.fill: parent; onClicked: toolsOpen = false }
        Rectangle {
            id: toolsPanel
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 240
            color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#f5f5f5"
            z: 11
            MouseArea { anchors.fill: parent }  // 拦截点击，防止穿透到scrim
            ColumnLayout {
                anchors.fill: parent
                spacing: 0
                Label {
                    text: "工具"; font.bold: true
                    color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                    padding: 16
                }
                ItemDelegate {
                    width: toolsPanel.width
                    Layout.fillWidth: true
                    text: "刷新当前栏"
                    icon.source: (root.Material.theme === Material.Dark ? "file:svg/refresh-cw-svgrepo-com_white.svg" : "file:svg/refresh-cw-svgrepo-com.svg")
                    icon.width: 18
                    icon.height: 18
                    onClicked: { rootObj.activePanel.refresh(); toolsOpen = false }
                }
                ItemDelegate {
                    width: toolsPanel.width
                    Layout.fillWidth: true
                    text: "同级对齐"
                    icon.source: (root.Material.theme === Material.Dark ? "file:svg/code-compare-svgrepo-com_white.svg" : "file:svg/code-compare-svgrepo-com.svg")
                    icon.width: 18
                    icon.height: 18
                    onClicked: { rootObj.syncOther(); toolsOpen = false }
                }
                Item { Layout.fillHeight: true }
            }
        }
    }

    // ============ 滚动位置恢复 ============

    // ============ Toast ============
    Rectangle {
        id: toast
        z: 30
        width: Math.min(root.width - 80, toastLabel.implicitWidth + 40)
        height: 40
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottomMargin: 60
        radius: 20
        color: "#cc000000"
        visible: false
        Label { id: toastLabel; anchors.centerIn: parent; color: "white"; padding: 10 }
        function open() { toast.visible = true; toastAnim.restart() }
        SequentialAnimation {
            id: toastAnim
            PauseAnimation { duration: 1500 }
            PropertyAction { target: toast; property: "visible"; value: false }
        }
    }

    // ============ 致谢面板（从右侧滑入）============
    Rectangle {
        id: aboutScrim
        anchors.fill: parent
        color: "#80000000"
        visible: aboutOpen
        z: 30
        // 点击遮罩关闭
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onClicked: aboutOpen = false
        }
        Rectangle {
            id: aboutPanel
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 360
            z: 1  // 比遮罩的 MouseArea 高
            color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#f5f5f5"
            border.width: 1
            border.color: root.Material.theme === Material.Dark ? "#444" : "#ddd"
            // 面板内部拦截所有点击事件，不让冒泡到遮罩
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 20
                spacing: 20

                // 顶部标题栏
                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        text: "致谢"
                        font.bold: true
                        font.pixelSize: 18
                        color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        text: "×"
                        Material.background: "transparent"
                        onClicked: aboutOpen = false
                    }
                }

                // 内容
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 16

                    Label {
                        text: "感谢以下人员的帮助"
                        font.pixelSize: 14
                        font.bold: true
                        color: root.Material.theme === Material.Dark ? "#ccc" : "#333"
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Label {
                            text: "• 豆包"
                            font.pixelSize: 13
                            color: root.Material.theme === Material.Dark ? "#bbb" : "#555"
                        }
                        Label {
                            text: "   提供Ui和排版多处优化"
                            font.pixelSize: 11
                            color: "#888"
                        }

                        Label {
                            text: "• DeepSeek"
                            font.pixelSize: 13
                            color: root.Material.theme === Material.Dark ? "#bbb" : "#555"
                        }
                        Label {
                            text: "    核心功能等多处实现"
                            font.pixelSize: 11
                            color: "#888"
                        }

                        Label {
                            text: "• 智普"
                            font.pixelSize: 13
                            color: root.Material.theme === Material.Dark ? "#bbb" : "#555"
                        }
                        Label {
                            text: "    核心功能等多处实现"
                            font.pixelSize: 11
                            color: "#888"
                        }

                        Label {
                            text: "• dania nxd"
                            font.pixelSize: 13
                            color: root.Material.theme === Material.Dark ? "#bbb" : "#555"
                        }
                        Label {
                            text: "    担主要开发和测试者"
                            font.pixelSize: 11
                            color: "#888"
                        }
                    }

                    Item { Layout.fillHeight: true }

                }
            }
        }
    }

    // ============ 路径输入对话框 ============
    Dialog {
        id: pathInputDialog
        title: "跳转目录"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        implicitWidth: 520
        onAccepted: rootObj.activePanel.navigate(pathInputField.text)
        ColumnLayout {
            width: 480
            TextField {
                id: pathInputField
                placeholderText: "/data/xxx"
                Layout.fillWidth: true
                text: rootObj.activePanel.path
            }
        }
    }

    // ============ 新建弹窗 ============
    Dialog {
        id: newDialog
        title: "新建"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Cancel
        implicitWidth: 520
        onAccepted: newDialog.close()
        ColumnLayout {
            width: 480
            TextField { id: newName; placeholderText: "名称"; Layout.fillWidth: true }
            RowLayout {
                spacing: 8
                Button {
                    text: "文件"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 100
                    onClicked: { rootObj.createEntry(newName.text, false); newDialog.close(); newName.text = "" }
                }
                Button {
                    text: "文件夹"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 100
                    onClicked: { rootObj.createEntry(newName.text, true); newDialog.close(); newName.text = "" }
                }
            }
        }
    }

    // ============ 行右键菜单 ============
    // 为什么要 modal + 把遮罩换成透明：
    // Menu 是非模态 Popup，默认的 CloseOnPressOutside 只管"关"，不消费这次点击
    // → 想关菜单却穿透点到下面的行（点到文件直接进查看，点到文件夹直接进目录）。
    // 设成 modal 后，外面那一下会被遮罩吃掉、菜单关掉、下面的行不受影响；
    // 再把 Overlay.modal 换成空的 Item，避免整屏变暗（只想吃点击，不想改外观）。
    Menu {
        id: rowMenu
        modal: true
        Overlay.modal: Item {}
        property string panelName: "left"
        property string entryName: ""
        property bool isDir: false
        property string mode: ""          // 行数据里的权限串，如 "-rwxrwx---"
        // 「运行」只对"像可执行文件"的显示：
        //   1) 后缀是脚本/二进制（.sh .rc .so 这些 —— 明确要的）
        //   2) 没有后缀、但带执行权限位的（如 /system/bin 下的二进制）
        // 为什么不拿"带 x 位"当唯一判据：实测这台手机的 /sdcard 上有 .zip 也带 x
        // （`-rwxrwx---`），那样 zip 又会冒出「运行」，正是要修掉的现象。
        readonly property var execExts: ["sh", "rc", "so", "bash", "zsh", "ksh", "run", "bin",
                                         "elf", "py", "pl", "lua"]
        readonly property var coreExts: ["sh", "rc", "so", "bash", "zsh", "ksh"]
        readonly property string ext: {
            var n = entryName.toLowerCase()
            var i = n.lastIndexOf(".")
            return i <= 0 ? "" : n.substring(i + 1)
        }
        readonly property bool hasExecBit: mode.length >= 10 && mode.charAt(3) === "x"
        readonly property bool execExt: execExts.indexOf(ext) >= 0
        readonly property bool runnable: !isDir && (execExt || (ext === "" && hasExecBit))
        // 不是 .sh/.rc/.so 这类脚本 → 点「运行」先弹一个确认
        readonly property bool needConfirm: runnable && coreExts.indexOf(ext) < 0
        // 右键会把那一行选中（蓝高亮）。用户"取消"菜单（点外面 / Esc）时要把高亮还原成
        // 右键之前的样子；点了菜单里的功能则保留高亮（表示就是在操作这一行）。
        // 以前没这问题，是因为关菜单那一下会穿透点到下面的行、顺手把高亮冲掉了；
        // 修了穿透之后高亮就留在那儿了 —— 所以这里要显式还原。
        property var selBackup: null
        property bool used: false
        onClosed: {
            if (!used && selBackup !== null)
                root.setSelMap(panelName, selBackup)
            selBackup = null
            used = false
        }
        MenuItem {
            text: rowMenu.isDir ? "进入" : "打开"
            onTriggered: {
                rowMenu.used = true
                var panel = rowMenu.panelName === "left" ? leftPanel : rightPanel
                var p = panel.fullPath(rowMenu.entryName)
                if (rowMenu.isDir) panel.navigate(p)
                else rootObj.openFile(p)
            }
        }
        MenuItem {
            text: "复制路径"
            onTriggered: {
                rowMenu.used = true
                var p = (rowMenu.panelName === "left" ? leftPanel : rightPanel).fullPath(rowMenu.entryName)
                rootObj.copyToClipboard(p)
                toastLabel.text = "已复制: " + p
                toast.open()
            }
        }
        MenuItem {
            text: "重命名…"
            onTriggered: {
                rowMenu.used = true
                renameField.text = rowMenu.entryName
                renameDialog.open()
            }
        }
        MenuItem {
            text: "复制到对侧栏"
            onTriggered: {
                rowMenu.used = true
                rootObj.copyToOther(rowMenu.panelName, rowMenu.entryName)
            }
        }
        MenuItem {
            text: "删除"
            onTriggered: {
                rowMenu.used = true
                deleteLabel.text = rowMenu.isDir
                    ? "删除文件夹 " + rowMenu.entryName + " 及其全部内容？"
                    : "删除文件 " + rowMenu.entryName + "？"
                deleteDialog.open()
            }
        }
        MenuItem {
            text: "属性"
            onTriggered: {
                rowMenu.used = true
                fileInfo = rootObj.getFileInfo(rowMenu.panelName, rowMenu.entryName)
                propsDialog.open()
            }
        }
        // 「运行」要"该有才有"。注意：MenuItem 上的 visible:false 在 Menu 里**不生效** ——
        // 实测被 hidden 的项键盘依然能选中并触发，用户也看到文件夹/txt 上照样有「运行」。
        // 所以动态增删：
        //   * 不能用 Instantiator：它把项挂在自己名下，不算 Menu 的直接子项，等于没加进去
        //   * 不能用 Repeater：能加进去，但项跑到菜单第 1 位（顺序不对）
        // 用 insertItem(count, item) 显式追加到最后，关闭时移除并销毁。
        Component {
            id: runItemComp
            MenuItem {
                text: "运行"
                onTriggered: {
                    rowMenu.used = true
                    if (rowMenu.needConfirm)
                        runConfirmDialog.open()    // 不是脚本类型 → 先提示确认
                    else
                        runDialog.open()
                }
            }
        }
        property MenuItem runItem: null
        function syncRunItem() {
            if (runnable && runItem === null) {
                runItem = runItemComp.createObject(null)
                rowMenu.insertItem(rowMenu.count, runItem)      // 追加到最后一项
            } else if (!runnable && runItem !== null) {
                rowMenu.removeItem(runItem)
                runItem.destroy()
                runItem = null
            }
        }
        onRunnableChanged: syncRunItem()
    }

    // 不是 .sh/.rc/.so 这类脚本却点了「运行」→ 先提示一下（runFile 会先 chmod +x 再执行，
    // 对普通文件来说是会真去执行的，务必让用户确认）
    Dialog {
        id: runConfirmDialog
        title: "确认执行"
        modal: true
        anchors.centerIn: parent
        ColumnLayout {
            spacing: 16
            Label {
                padding: 12
                wrapMode: Label.WrapAnywhere
                text: "「" + rowMenu.entryName + "」不是可执行文件\n"
                      + "（不是 .sh / .rc / .so 这类脚本）\n\n"
                      + "是否仍要执行？"
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                Button {
                    text: "取消"
                    onClicked: runConfirmDialog.close()
                }
                Button {
                    text: "仍然执行"
                    highlighted: true
                    onClicked: {
                        runConfirmDialog.close()
                        runDialog.open()
                    }
                }
            }
        }
    }

    Dialog {
        id: renameDialog
        title: "重命名"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        implicitWidth: 480
        onAccepted: rootObj.renameEntry(rowMenu.panelName, rowMenu.entryName, renameField.text)
        ColumnLayout {
            width: 440
            TextField { id: renameField; Layout.fillWidth: true }
        }
    }

    Dialog {
        id: deleteDialog
        title: "确认删除"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: rootObj.deleteEntry(rowMenu.panelName, rowMenu.entryName, rowMenu.isDir)
        Label { id: deleteLabel; padding: 12; wrapMode: Label.WrapAnywhere }
    }

    Dialog {
        id: runDialog
        title: rowMenu.entryName
        modal: true
        anchors.centerIn: parent
        ColumnLayout {
            spacing: 20
            // 提示文字
            Label {
                text: "请选择执行模式"
                color: "#888"
                font.pixelSize: 14
            }
            // 选项
            CheckBox {
                id: chkRunAsRoot
                text: "使用 root 权限执行"
                checked: true
            }
            // 间距
            Item { Layout.preferredHeight: 10 }
            // 按钮行 - 右对齐
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                Button {
                    text: "编辑"
                    onClicked: {
                        var panel = rowMenu.panelName === "left" ? leftPanel : rightPanel
                        var p = panel.fullPath(rowMenu.entryName)
                        rootObj.openFile(p)
                        runDialog.close()
                    }
                }
                Button {
                    text: "取消"
                    onClicked: runDialog.close()
                }
                Button {
                    text: "确定"
                    highlighted: true
                    onClicked: {
                        rootObj.runFile(rowMenu.panelName, rowMenu.entryName, chkRunAsRoot.checked)
                        runDialog.close()
                    }
                }
            }
        }
    }

    Dialog {
        id: propsDialog
        title: "文件属性"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        implicitWidth: 650
        implicitHeight: 600
        onAccepted: {
            var perms = {
                user_r: chkUserR.checked,
                user_w: chkUserW.checked,
                user_x: chkUserX.checked,
                group_r: chkGroupR.checked,
                group_w: chkGroupW.checked,
                group_x: chkGroupX.checked,
                other_r: chkOtherR.checked,
                other_w: chkOtherW.checked,
                other_x: chkOtherX.checked
            }
            rootObj.chmodFile(rowMenu.panelName, rowMenu.entryName, perms)
        }
        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 12
            spacing: 12

            // 基本信息
            GridLayout {
                columns: 2
                columnSpacing: 12
                rowSpacing: 6
                Layout.fillWidth: true
                Label { text: "名称:"; color: "#888" }
                Label { text: (fileInfo || {}).name || ""; Layout.fillWidth: true; elide: Label.ElideMiddle }
                Label { text: "路径:"; color: "#888" }
                Label { text: (fileInfo || {}).path || ""; Layout.fillWidth: true; elide: Label.ElideMiddle; font.pixelSize: 10 }
                Label { text: "类型:"; color: "#888" }
                Label { text: (fileInfo || {}).type || "" }
                Label { text: "大小:"; color: "#888" }
                Label { text: (fileInfo || {}).size_str || "" }
                Label { text: "修改时间:"; color: "#888" }
                Label { text: (fileInfo || {}).mtime || "" }
                Label { text: "所有者:"; color: "#888" }
                Label { text: (fileInfo || {}).owner || "" }
                Label { text: "用户组:"; color: "#888" }
                Label { text: (fileInfo || {}).group || "" }
            }

            // 分隔线
            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: root.Material.theme === Material.Dark ? "#444" : "#ddd"
            }

            // 权限编辑
            Label { text: "权限"; color: "#888"; font.pixelSize: 11 }
            GridLayout {
                columns: 4
                columnSpacing: 16
                rowSpacing: 8
                Layout.fillWidth: true

                // 表头
                Item {}
                Label { text: "读"; color: "#888"; font.pixelSize: 10; Layout.alignment: Qt.AlignHCenter }
                Label { text: "写"; color: "#888"; font.pixelSize: 10; Layout.alignment: Qt.AlignHCenter }
                Label { text: "执行"; color: "#888"; font.pixelSize: 10; Layout.alignment: Qt.AlignHCenter }

                // 所有者
                Label { text: "所有者:"; color: "#888" }
                CheckBox { id: chkUserR; checked: (fileInfo || {}).user_r || false }
                CheckBox { id: chkUserW; checked: (fileInfo || {}).user_w || false }
                CheckBox { id: chkUserX; checked: (fileInfo || {}).user_x || false }

                // 用户组
                Label { text: "用户组:"; color: "#888" }
                CheckBox { id: chkGroupR; checked: (fileInfo || {}).group_r || false }
                CheckBox { id: chkGroupW; checked: (fileInfo || {}).group_w || false }
                CheckBox { id: chkGroupX; checked: (fileInfo || {}).group_x || false }

                // 其他
                Label { text: "其他:"; color: "#888" }
                CheckBox { id: chkOtherR; checked: (fileInfo || {}).other_r || false }
                CheckBox { id: chkOtherW; checked: (fileInfo || {}).other_w || false }
                CheckBox { id: chkOtherX; checked: (fileInfo || {}).other_x || false }
            }

            // 实时显示当前权限
            Label {
                text: {
                    var u = (chkUserR.checked ? 4 : 0) + (chkUserW.checked ? 2 : 0) + (chkUserX.checked ? 1 : 0)
                    var g = (chkGroupR.checked ? 4 : 0) + (chkGroupW.checked ? 2 : 0) + (chkGroupX.checked ? 1 : 0)
                    var o = (chkOtherR.checked ? 4 : 0) + (chkOtherW.checked ? 2 : 0) + (chkOtherX.checked ? 1 : 0)
                    return "当前权限: " + u + g + o
                }
                color: "#6fd3c4"
                font.pixelSize: 10
            }
        }
    }

    // ============ 书签右键菜单 ============
    // 同样要 modal + 透明遮罩：不然关菜单那一下会穿透去"跳转到该书签"（同理，行为很突兀）
    Menu {
        id: bookmarkMenu
        modal: true
        Overlay.modal: Item {}
        property string currentPath: ""
        MenuItem {
            text: "编辑备注"
            onTriggered: {
                editNoteField.text = ""
                editNoteDialog.open()
            }
        }
        MenuItem {
            text: "移动到分组"
            onTriggered: {
                bookmarkMenu.close()            // 先关父菜单，免得两层 modal 互相挡
                moveGroupMenu.currentPath = bookmarkMenu.currentPath
                moveGroupMenu.popup()
            }
        }
        MenuItem {
            text: "删除"
            onTriggered: rootObj.removeBookmarkByPath(bookmarkMenu.currentPath)
        }
    }

    // 移动到分组子菜单（父菜单已经先关了，它自己也要 modal，免得关它那一下穿透到书签行上）
    Menu {
        id: moveGroupMenu
        modal: true
        Overlay.modal: Item {}
        title: "移动到分组"
        property string currentPath: ""
        // 动态生成所有分组
        Repeater {
            model: rootObj.bookmarkGroups
            MenuItem {
                text: modelData
                onTriggered: rootObj.moveBookmarkToGroupByPath(moveGroupMenu.currentPath, modelData)
            }
        }
        MenuSeparator {}
        MenuItem {
            text: "新建分组..."
            onTriggered: {
                newGroupField.text = ""
                newGroupDialog.open()
            }
        }
    }

    // 编辑备注对话框
    Dialog {
        id: editNoteDialog
        title: "编辑备注"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: rootObj.updateBookmarkNoteByPath(bookmarkMenu.currentPath, editNoteField.text)
        ColumnLayout {
            spacing: 12
            TextField {
                id: editNoteField
                Layout.preferredWidth: 300
                placeholderText: "输入备注..."
            }
        }
    }

    // 新建分组对话框
    Dialog {
        id: newGroupDialog
        title: "新建分组"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: rootObj.moveBookmarkToGroupByPath(bookmarkMenu.currentPath, newGroupField.text)
        ColumnLayout {
            spacing: 12
            TextField {
                id: newGroupField
                Layout.preferredWidth: 300
                placeholderText: "输入新分组名..."
            }
        }
    }

    // 仅新建分组对话框（只输名字）
    Dialog {
        id: newGroupOnlyDialog
        title: "新建分组"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: {
            // 创建空分组，自动出现在分组按钮行
            var name = newGroupOnlyField.text.trim()
            if (name) {
                // 添加一个隐藏的占位书签来创建分组
                rootObj.addBookmark("", name + " (空)", "", name)
                // 标记为空分组（path 为空）
            }
        }
        ColumnLayout {
            spacing: 12
            TextField {
                id: newGroupOnlyField
                Layout.preferredWidth: 300
                placeholderText: "输入分组名..."
            }
        }
    }

    // 添加书签对话框
    Dialog {
        id: addBookmarkDialog
        title: "添加书签"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: {
            var path = rootObj.activePanel.path
            var name = bookmarkNameField.text || path.split("/").pop() || "/"
            rootObj.addBookmark(path, name, bookmarkNoteField.text, bookmarkGroupField.text || "默认")
        }
        ColumnLayout {
            spacing: 12
            TextField {
                id: bookmarkNameField
                Layout.preferredWidth: 350
                placeholderText: "书签名称（留空用文件夹名）"
            }
            TextField {
                id: bookmarkGroupField
                Layout.preferredWidth: 350
                placeholderText: "分组（默认）"
            }
            TextField {
                id: bookmarkNoteField
                Layout.preferredWidth: 350
                placeholderText: "备注..."
            }
        }
    }

    Connections {
        target: rootObj
        function onFileOpened(path, content, truncated) {
            editPath = path
            editContent = content
            root.editorOpen = true
        }
        function onImageOpened(localPath) {
            imageSource = localPath
            imageArea.imgScale = 1.0
            img.offX = 0
            img.offY = 0
            // 卡片弹窗是覆盖层，浏览器界面保持在下面显示
            if (root.editorOpen) root.editorOpen = false
            imageScrim.visible = true
        }
        function onToastMessage(msg) {
            toastLabel.text = msg
            toast.open()
        }
        function onUploadFinished(panelName, ok, message) {
            toastLabel.text = message
            toast.open()
            if (panelName === "left") leftPanel.refresh()
            else rightPanel.refresh()
        }
    }

    Component.onCompleted: {
        leftPanel.navigate("/data")
        rightPanel.navigate("/storage/emulated/0")
    }
}
