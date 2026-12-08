// D2 spike: the Settings page in Qt Quick (see ../README.md).
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

ApplicationWindow {
    visible: true
    width: 540
    height: 1038
    title: "Settings"
    color: "#f4f5f7"
    font.family: "DejaVu Sans"

    // A row: title (and subtitle) on the left, an optional control on the right.
    component SettingRow: Item {
        id: settingRow
        property string title
        property string subtitle: ""
        default property alias end: endSlot.data
        Layout.fillWidth: true
        implicitHeight: 64
        Column {
            anchors.left: parent.left
            anchors.leftMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            spacing: 2
            Label { text: settingRow.title; font.pixelSize: 18; color: "#111827" }
            Label { text: settingRow.subtitle; visible: settingRow.subtitle !== ""; font.pixelSize: 14; color: "#6b7280" }
        }
        Item {
            id: endSlot
            anchors.right: parent.right
            anchors.rightMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            width: childrenRect.width
            height: childrenRect.height
        }
    }

    component Section: Label {
        Layout.leftMargin: 16
        Layout.topMargin: 18
        Layout.bottomMargin: 6
        font.pixelSize: 15
        font.bold: true
        color: "#3b5bdb"
    }

    component Card: Rectangle {
        default property alias rows: rowsCol.data
        Layout.fillWidth: true
        Layout.leftMargin: 12
        Layout.rightMargin: 12
        implicitHeight: rowsCol.implicitHeight
        radius: 14
        color: "white"
        ColumnLayout { id: rowsCol; width: parent.width; spacing: 0 }
    }

    Flickable {
        anchors.fill: parent
        contentHeight: page.implicitHeight + 24
        boundsBehavior: Flickable.StopAtBounds
        ColumnLayout {
            id: page
            width: parent.width
            spacing: 0
            Label {
                text: "Settings"; font.pixelSize: 30; font.bold: true; color: "#111827"
                Layout.leftMargin: 16; Layout.topMargin: 24; Layout.bottomMargin: 8
            }

            Section { text: "Connections" }
            Card {
                SettingRow { title: "Wi-Fi"; subtitle: "Connected"; Switch { checked: true } }
                SettingRow { title: "Bluetooth"; Switch {} }
                SettingRow { title: "Mobile data"; Switch { checked: true } }
                SettingRow { title: "Flight mode"; Switch {} }
            }

            Section { text: "Display" }
            Card {
                SettingRow { title: "Brightness"; Slider { from: 1; to: 100; value: 70; width: 340 } }
                SettingRow { title: "Dark theme"; Switch {} }
                SettingRow { title: "Rotation lock"; Switch {} }
                SettingRow { title: "Font size"; subtitle: "Default" }
            }

            Section { text: "Sound and notifications" }
            Card {
                SettingRow { title: "Volume"; Slider { from: 1; to: 100; value: 50; width: 370 } }
                SettingRow { title: "Do not disturb"; Switch {} }
                SettingRow { title: "Ringtone"; subtitle: "Default" }
            }

            Section { text: "Device" }
            Card {
                SettingRow { title: "Storage"; subtitle: "12.4 GB of 64 GB used"; ProgressBar { value: 12.4 / 64; width: 140 } }
                SettingRow { title: "Memory"; subtitle: "1.2 GB free of 2 GB" }
                SettingRow { title: "About phone"; subtitle: "TantraOS 0.1" }
            }
        }
    }
}
