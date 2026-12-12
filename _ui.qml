
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Dialogs
import QtQuick.Window
import QtQuick.Effects

ApplicationWindow {
    id: root
    visible: true
    width: 1280
    height: 800
    title: "Android Root Browser"

    Material.theme: rootObj.theme === "dark" ? Material.Dark : Material.Light
    Material.accent: Material.Teal

    // ============ 状态 ============
    property bool sidebarOpen: false
    property bool toolsOpen: false
    property string editPath: ""
    property string editContent: ""

    // ============ 主布局 ============
    StackLayout {
        anchors.fill: parent
        currentIndex: browserView.visible ? 0 : 1

        // ---------- 浏览器 ----------
        ColumnLayout {
            id: browserView
            spacing: 0

            // 顶栏
            ToolBar {
                Material.background: root.Material.theme === Material.Dark ? "#252525" : "#ffffff"
                Layout.fillWidth: true
                RowLayout {
                    anchors.fill: parent
                    spacing: 4
                    Button {
                        icon.source: "file:svg/list-ul-alt-svgrepo-com.svg"
                        icon.width: 40
                        icon.height: 40
                        implicitWidth: 52
                        implicitHeight: 52
                        Material.background: "transparent"
                        onClicked: sidebarOpen = !sidebarOpen
                    }
                    // 路径：纯文字显示，点击复制，长按输入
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
                                id: pathLabel
                                anchors.centerIn: parent
                                text: rootObj.activeName === "left" ? leftPanel.path : rightPanel.path
                                elide: Label.ElideMiddle
                                horizontalAlignment: Label.AlignHCenter
                                color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                            }
                        }
                        Label {
                            id: statsLabel
                            Layout.fillWidth: true
                            Layout.preferredHeight: 16
                            text: rootObj.activeName === "left" ? leftPanel.stats : rightPanel.stats
                            font.pixelSize: 10
                            horizontalAlignment: Label.AlignHCenter
                            color: "#888"
                        }
                    }
                    Button {
                        icon.source: "file:svg/circle-dots-vertical-svgrepo-com.svg"
                        icon.width: 45
                        icon.height: 45
                        implicitWidth: 56
                        implicitHeight: 56
                        Material.background: "transparent"
                        onClicked: toolsOpen = !toolsOpen
                    }
                }
            }

            // 双栏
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
                            delegate: ItemDelegate {
                                width: ListView.view.width - 14
                                height: 44
                                onPressed: rootObj.setActive("left")
                                onClicked: {
                                    rootObj.setActive("left")
                                    leftPanel.saveScroll(leftList.contentY)
                                    leftPanel.activateRow(index)
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 8
                                    anchors.rightMargin: 12
                                    spacing: 6
                                    Item {
                                        Layout.preferredWidth: 24
                                        Layout.preferredHeight: 24
                                        Layout.alignment: Qt.AlignVCenter
                                        Image {
                                            anchors.fill: parent
                                            source: modelData.isDir ? "file:svg/file-horizontal-svgrepo-com.svg" : "file:svg/memo-svgrepo-com.svg"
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
                                        color: "#7ec"
                                        Layout.preferredWidth: 75
                                        font.pixelSize: 10
                                    }
                                    Label {
                                        text: modelData.size
                                        color: "#aa7"
                                        Layout.preferredWidth: 55
                                        horizontalAlignment: Text.AlignRight
                                        font.pixelSize: 10
                                    }
                                }
                            }
                            onModelChanged: timer.restart()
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
                            delegate: ItemDelegate {
                                width: ListView.view.width - 14
                                height: 44
                                onPressed: rootObj.setActive("right")
                                onClicked: {
                                    rootObj.setActive("right")
                                    rightPanel.saveScroll(rightList.contentY)
                                    rightPanel.activateRow(index)
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 8
                                    anchors.rightMargin: 12
                                    spacing: 6
                                    Item {
                                        Layout.preferredWidth: 24
                                        Layout.preferredHeight: 24
                                        Layout.alignment: Qt.AlignVCenter
                                        Image {
                                            anchors.fill: parent
                                            source: modelData.isDir ? "file:svg/file-horizontal-svgrepo-com.svg" : "file:svg/memo-svgrepo-com.svg"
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
                                        color: "#7ec"
                                        Layout.preferredWidth: 75
                                        font.pixelSize: 10
                                    }
                                    Label {
                                        text: modelData.size
                                        color: "#aa7"
                                        Layout.preferredWidth: 55
                                        horizontalAlignment: Text.AlignRight
                                        font.pixelSize: 10
                                    }
                                }
                            }
                            onModelChanged: restoreRight.restart()
                        }
                    }
                }
            }

            // 底栏 dock
            ToolBar {
                Material.background: root.Material.theme === Material.Dark ? "#252525" : "#ffffff"
                Layout.fillWidth: true
                RowLayout {
                    anchors.centerIn: parent
                    spacing: 8
                    Button {
                        icon.source: "file:svg/arrow-square-left-svgrepo-com.svg"
                        icon.width: 20
                        icon.height: 20
                        onClicked: { rootObj.activePanel.saveScroll(rootObj.activeName === "left" ? leftList.contentY : rightList.contentY); rootObj.activePanel.back() }
                    }
                    Button {
                        icon.source: "file:svg/arrow-square-right-svgrepo-com.svg"
                        icon.width: 20
                        icon.height: 20
                        onClicked: { rootObj.activePanel.saveScroll(rootObj.activeName === "left" ? leftList.contentY : rightList.contentY); rootObj.activePanel.forward() }
                    }
                    Button {
                        icon.source: "file:svg/plus-svgrepo-com.svg"
                        icon.width: 20
                        icon.height: 20
                        onClicked: newDialog.open()
                    }
                    Button {
                        icon.source: "file:svg/code-compare-svgrepo-com.svg"
                        icon.width: 20
                        icon.height: 20
                        onClicked: rootObj.syncOther()
                    }
                    Button {
                        icon.source: "file:svg/arrow-sm-up-svgrepo-com.svg"
                        icon.width: 20
                        icon.height: 20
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
                text: editPath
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
                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
            }
            ToolBar {
                Material.background: root.Material.theme === Material.Dark ? "#252525" : "#ffffff"
                Layout.fillWidth: true
                RowLayout {
                    anchors.centerIn: parent
                    spacing: 8
                    ToolButton {
                        text: "← 返回"
                        onClicked: browserView.visible = true
                    }
                    ToolButton {
                        text: "💾 保存"
                        onClicked: rootObj.saveFile(editPath, editArea.text)
                    }
                }
            }
        }
    }

    // ============ 侧边设置栏 ============
    Rectangle {
        id: sidebarScrim
        anchors.fill: parent
        color: "#80000000"
        visible: sidebarOpen
        z: 10
        MouseArea {
            anchors.fill: parent
            onClicked: sidebarOpen = false
        }
        Rectangle {
            id: sidebar
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 260
            color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#f5f5f5"
            z: 11
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 12
                Label {
                    text: rootObj.deviceInfo()
                    font.bold: true
                    color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                }
                Label {
                    text: "外观"
                    color: root.Material.theme === Material.Dark ? "#888" : "#888"
                }
                Button {
                    text: rootObj.theme === "dark" ? "切换到浅色" : "切换到深色"
                    icon.source: rootObj.theme === "dark" ? "file:svg/certificate-svgrepo-com.svg" : "file:svg/sparkles-svgrepo-com.svg"
                    icon.width: 18
                    icon.height: 18
                    Layout.fillWidth: true
                    onClicked: rootObj.setTheme(rootObj.theme === "dark" ? "light" : "dark")
                }
                Item { Layout.fillHeight: true }
                Label {
                    text: "双栏文件浏览器 · adb root"
                    color: "#666"
                    font.pixelSize: 10
                }
            }
        }
    }

    // ============ 右侧工具栏 ============
    Rectangle {
        id: toolsScrim
        anchors.fill: parent
        color: "#80000000"
        visible: toolsOpen
        z: 10
        MouseArea {
            anchors.fill: parent
            onClicked: toolsOpen = false
        }
        Rectangle {
            id: toolsPanel
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 240
            color: root.Material.theme === Material.Dark ? "#1e1e1e" : "#f5f5f5"
            z: 11
            ColumnLayout {
                anchors.fill: parent
                spacing: 0
                Label {
                    text: "工具"
                    font.bold: true
                    color: root.Material.theme === Material.Dark ? "#eee" : "#111"
                    padding: 16
                }
                ItemDelegate {
                    width: toolsPanel.width
                    Layout.fillWidth: true
                    text: "刷新当前栏"
                    icon.source: "file:svg/refresh-cw-svgrepo-com.svg"
                    icon.width: 18
                    icon.height: 18
                    onClicked: { rootObj.activePanel.refresh(); toolsOpen = false }
                }
                ItemDelegate {
                    width: toolsPanel.width
                    Layout.fillWidth: true
                    text: "同级对齐"
                    onClicked: { rootObj.syncOther(); toolsOpen = false }
                }
                Item { Layout.fillHeight: true }
            }
        }
    }

    // ============ 滚动位置恢复 ============
    Connections {
        target: rootObj
        function onActiveChanged() {
            pathLabel.opacity = 0
            statsLabel.opacity = 0
            fadeIn.start()
        }
    }
    SequentialAnimation {
        id: fadeIn
        NumberAnimation {
            target: pathLabel
            property: "opacity"
            to: 1
            duration: 250
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            target: statsLabel
            property: "opacity"
            to: 1
            duration: 250
            easing.type: Easing.OutCubic
        }
    }
    Timer {
        id: timer
        interval: 0
        onTriggered: leftList.contentY = leftPanel.restoreScroll()
    }
    Timer {
        id: restoreRight
        interval: 0
        onTriggered: rightList.contentY = rightPanel.restoreScroll()
    }

    // ============ Toast 提示 ============
    Rectangle {
        id: toast
        width: Math.min(root.width - 80, toastLabel.implicitWidth + 40)
        height: 40
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottomMargin: 60
        radius: 20
        color: "#cc000000"
        visible: false
        Label {
            id: toastLabel
            anchors.centerIn: parent
            color: "white"
            padding: 10
        }
        function open() {
            toast.visible = true
            toastAnim.restart()
        }
        SequentialAnimation {
            id: toastAnim
            PauseAnimation { duration: 1500 }
            PropertyAction { target: toast; property: "visible"; value: false }
        }
    }

    // ============ 路径输入对话框 ============
    Dialog {
        id: pathInputDialog
        title: "跳转目录"
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: {
            rootObj.activePanel.navigate(pathInputField.text)
        }
        ColumnLayout {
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
        onAccepted: newDialog.close()
        ColumnLayout {
            TextField {
                id: newName
                placeholderText: "名称"
                Layout.fillWidth: true
            }
            RowLayout {
                Button {
                    text: "文件"
                    onClicked: {
                        rootObj.createEntry(newName.text, false)
                        newDialog.close()
                        newName.text = ""
                    }
                }
                Button {
                    text: "文件夹"
                    onClicked: {
                        rootObj.createEntry(newName.text, true)
                        newDialog.close()
                        newName.text = ""
                    }
                }
            }
        }
    }

    // ============ 信号 ============
    Connections {
        target: rootObj
        function onFileOpened(path, content) {
            editPath = path
            editContent = content
            browserView.visible = false
        }
    }

    Component.onCompleted: {
        leftPanel.navigate("/data")
        rightPanel.navigate("/storage/emulated/0")
    }
}
