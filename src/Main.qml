import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick3D as Q3D

ApplicationWindow {
    id: win
    width: 1100
    height: 760
    minimumWidth: 720
    minimumHeight: 520
    visible: true
    title: "Print HUD"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property string mono: "monospace"
    // Shades of the foreground over the background, opaque so lines drawn in
    // them in 3D need no blending.
    readonly property color dim: Qt.tint(theme.background, Qt.alpha(theme.foreground, 0.55))
    readonly property color faint: Qt.tint(theme.background, Qt.alpha(theme.foreground, 0.13))
    readonly property color warning: theme.colors.red || "#e06c75"
    readonly property bool working: backend.state === "PREPARE" || backend.state === "RUNNING"
                                    || backend.state === "PAUSE"

    // The view: the camera circles the model, turning by itself unless paused
    // or dragged.
    property real yaw: 35
    property real tilt: 24
    property real zoom: 1
    property bool spinning: true

    // The HUD scales with the window: 1 at its opening size, smaller as it
    // shrinks and larger, within reason, when it fills a big screen.
    readonly property real ui: Math.max(0.6, Math.min(1.8, Math.min(width / 1100, height / 760)))
    function px(size) {
        return Math.round(size * ui)
    }
    // A window too narrow for the readouts side by side, as a tiled one often
    // is, stacks them.
    readonly property bool narrow: width < 760

    // Bare keys stay out of the way while the settings' fields take typing.
    readonly property bool keysFree: !settings.opened && !abortConfirm.opened

    Shortcut { sequence: "?"; enabled: win.keysFree; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: win.keysFree; onActivated: Qt.quit() }
    Shortcut { sequence: "Space"; enabled: win.keysFree; onActivated: win.spinning = !win.spinning }
    Shortcut { sequence: "S"; enabled: win.keysFree; onActivated: settings.open() }
    Shortcut { sequences: ["+", "="]; enabled: win.keysFree; onActivated: win.zoomBy(1.15) }
    Shortcut { sequence: "-"; enabled: win.keysFree; onActivated: win.zoomBy(1 / 1.15) }
    Shortcut { sequence: "0"; enabled: win.keysFree; onActivated: { win.zoom = 1; win.tilt = 24 } }
    // Every watchdog key answers on screen with a short message, so you can tell it was pressed.
    property string toast: ""
    function say(text) { toast = text; toastTimer.restart() }
    Timer { id: toastTimer; interval: 2400; onTriggered: win.toast = "" }
    Shortcut {
        sequence: "P"; enabled: win.keysFree
        onActivated: {
            const resume = backend.state === "PAUSE"
            const ok = resume ? backend.resumePrint() : backend.pausePrint()
            win.say(ok ? (resume ? qsTr("Resume sent") : qsTr("Pause sent")) : qsTr("Not possible right now"))
        }
    }
    Shortcut {
        sequence: "X"; enabled: win.keysFree
        onActivated: win.canAbort ? abortConfirm.open() : win.say(qsTr("Nothing to abort"))
    }
    Shortcut {
        sequence: "C"; enabled: win.keysFree
        onActivated: { backend.cameraVisible = !backend.cameraVisible; win.say(backend.cameraVisible ? qsTr("Camera panel shown") : qsTr("Camera panel hidden")) }
    }
    Shortcut {
        sequence: "L"; enabled: win.keysFree
        onActivated: win.say(backend.toggleChamberLight() ? qsTr("Chamber light toggled") : qsTr("Not possible right now"))
    }
    Shortcut {
        sequence: "W"; enabled: win.keysFree
        onActivated: { backend.watching = !backend.watching; win.say(backend.watching ? qsTr("Watchdog on") : qsTr("Watchdog off")) }
    }
    Shortcut { sequence: "D"; enabled: win.keysFree; onActivated: { backend.dismissAlert(); win.say(qsTr("Alert dismissed")) } }
    Shortcut { sequence: "T"; enabled: win.keysFree; onActivated: backend.testAlert() }
    Shortcut {
        sequence: "U"; enabled: win.keysFree
        onActivated: win.say(backend.copyRemoteLink() ? qsTr("Remote link copied") : qsTr("Remote view is off"))
    }

    // Whether there is a print on the printer to pause or stop.
    readonly property bool canAbort: backend.connection === "online"
                                     && (backend.state === "RUNNING" || backend.state === "PAUSE" || backend.state === "PREPARE")
    readonly property bool alerting: backend.watchLevel !== "ok"

    Component.onCompleted: if (backend.connection === "setup") settings.open()

    function zoomBy(factor) {
        zoom = Math.max(0.4, Math.min(5, zoom * factor))
    }

    function number(value) {
        // Reading the language makes a binding that shows a number re-render
        // when the language changes.
        return Math.round(value).toLocaleString(Qt.locale(translator.language), 'f', 0)
    }

    // What stg_cur means, from Bambu Lab's firmware.
    function stageName(stage) {
        switch (stage) {
        case 0: return qsTr("Printing")
        case 1: return qsTr("Auto bed leveling")
        case 2: return qsTr("Heating the bed")
        case 3: return qsTr("Vibration compensation")
        case 4: return qsTr("Changing filament")
        case 5: return qsTr("Paused")
        case 6: return qsTr("Out of filament")
        case 7: return qsTr("Heating the nozzle")
        case 8: return qsTr("Calibrating extrusion")
        case 9: return qsTr("Scanning the bed")
        case 10: return qsTr("Inspecting the first layer")
        case 11: return qsTr("Identifying the build plate")
        case 12: case 18: return qsTr("Calibrating the lidar")
        case 13: return qsTr("Homing")
        case 14: return qsTr("Cleaning the nozzle")
        case 15: return qsTr("Checking the nozzle temperature")
        case 16: return qsTr("Paused by you")
        case 17: return qsTr("Front cover fell off")
        case 19: return qsTr("Calibrating the flow")
        case 20: return qsTr("Nozzle temperature fault")
        case 21: return qsTr("Bed temperature fault")
        case 22: return qsTr("Unloading filament")
        case 23: return qsTr("Skipped steps")
        case 24: return qsTr("Loading filament")
        case 25: case 31: return qsTr("Calibrating motor noise")
        case 26: return qsTr("AMS lost")
        case 27: return qsTr("Heatbreak fan too slow")
        case 28: return qsTr("Chamber temperature fault")
        case 29: return qsTr("Cooling the chamber")
        case 30: return qsTr("Paused by the G-code")
        case 32: return qsTr("Filament around the nozzle")
        case 33: return qsTr("Cutter error")
        case 34: return qsTr("First layer error")
        case 35: return qsTr("Nozzle clogged")
        default: return ""
        }
    }

    readonly property string activity: {
        const state = backend.state
        if (backend.connection === "setup")
            return qsTr("Not set up")
        if (backend.connection === "connecting" && state === "")
            return qsTr("Connecting")
        if (backend.connection === "offline")
            return qsTr("Offline")
        if (state === "")
            return qsTr("Waiting for the printer")
        if (state === "IDLE")
            return qsTr("Idle")
        if (state === "FINISH")
            return qsTr("Finished")
        if (state === "FAILED")
            return qsTr("Failed")
        if (state === "SLICING")
            return qsTr("Slicing")
        if (backend.downloadPercent > 0)
            return qsTr("Downloading the job · %1%").arg(number(backend.downloadPercent))
        if (backend.downloadPercent === 0)
            return qsTr("Downloading the job")
        const named = stageName(backend.stage)
        if (state === "PAUSE")
            return backend.stage > 0 && named !== "" ? named : qsTr("Paused")
        if (named !== "")
            return named
        return state === "PREPARE" ? qsTr("Preparing") : qsTr("Printing")
    }

    readonly property string linkText: {
        switch (backend.connection) {
        case "setup": return qsTr("No printer set up")
        case "demo": return qsTr("Demo")
        case "online": return qsTr("Online · %1").arg(backend.host)
        case "connecting": return qsTr("Connecting to %1").arg(backend.host)
        default:
            if (backend.connectionError === "refused")
                return qsTr("The printer refused the access code. Check it on the printer's screen; it changes when refreshed.")
            if (backend.connectionError === "lost")
                return qsTr("Lost the printer, reconnecting")
            return qsTr("Can't reach %1").arg(backend.host)
        }
    }

    readonly property string modelText: {
        switch (backend.model) {
        case "waiting": return qsTr("The model shows once the printer has the whole job")
        case "loading": return qsTr("Fetching the model")
        case "notOnPrinter": return qsTr("The file being printed isn't on the printer's card")
        case "downloadFailed": return qsTr("Couldn't fetch the model from the printer")
        case "missingTool": return qsTr("Fetching the model needs curl and bsdtar")
        case "noGcode": return qsTr("The printed file has no G-code to show")
        case "ready": return ""
        default:
            return backend.connection === "online" || backend.connection === "demo" ? qsTr("No print running") : ""
        }
    }

    Q3D.View3D {
        id: view
        objectName: "view"
        // Between the readouts at the top and the progress at the bottom, so
        // the model is framed where nothing covers it.
        anchors.left: parent.left
        anchors.right: parent.right
        y: hud.y + topBand.y + topBand.height + win.px(12)
        height: Math.max(win.px(120), hud.y + progress.y - win.px(12) - y)

        environment: Q3D.SceneEnvironment {
            // The window shows through, and colors go out as the theme gives
            // them: tone mapping would darken the background into a band and
            // shift the accent away from the HUD's.
            backgroundMode: Q3D.SceneEnvironment.Transparent
            tonemapMode: Q3D.SceneEnvironment.TonemapModeNone
            antialiasingMode: Q3D.SceneEnvironment.MSAA
            antialiasingQuality: Q3D.SceneEnvironment.VeryHigh
        }

        // The point the camera circles: halfway up the model.
        Q3D.Node {
            y: backend.modelHeight / 2
            eulerRotation.y: win.yaw

            Q3D.Node {
                eulerRotation.x: -win.tilt

                Q3D.PerspectiveCamera {
                    z: Math.max(30, backend.modelSpan) * 2.1 / win.zoom
                    fieldOfView: 36
                    // Frames the model by the window's narrower side.
                    fieldOfViewOrientation: view.width < view.height ? Q3D.PerspectiveCamera.Horizontal
                                                                     : Q3D.PerspectiveCamera.Vertical
                    clipNear: 1
                    clipFar: 10000
                }
            }
        }

        Q3D.Model {
            geometry: backend.grid
            visible: backend.model === "ready"
            materials: Q3D.PrincipledMaterial {
                lighting: Q3D.PrincipledMaterial.NoLighting
                baseColor: win.faint
            }
        }

        Q3D.Model {
            geometry: backend.toolpath
            visible: backend.model === "ready"
            materials: Q3D.CustomMaterial {
                shadingMode: Q3D.CustomMaterial.Unshaded
                vertexShader: "qrc:/shaders/toolpath.vert"
                fragmentShader: "qrc:/shaders/toolpath.frag"
                property real cutoff: backend.fillHeight
                property real band: backend.layerHeight * 1.01
                // The wireframe draws the outer wall every few millimetres,
                // forty rings up the model at most.
                property real ghostStep: Math.max(backend.layerHeight,
                                                  Math.round(backend.modelHeight / 40 / backend.layerHeight) * backend.layerHeight)
                property color fillColor: theme.accent
                property color ghostColor: Qt.tint(theme.background, Qt.alpha(theme.accent, 0.5))
                property color hotColor: theme.foreground
                property color backColor: theme.background
            }
        }

        FrameAnimation {
            running: win.spinning && !turn.active && backend.model === "ready"
            onTriggered: win.yaw = (win.yaw + frameTime * 14) % 360
        }

        DragHandler {
            id: turn
            target: null
            property real startYaw
            property real startTilt
            onActiveChanged: if (active) { startYaw = win.yaw; startTilt = win.tilt }
            onTranslationChanged: if (active) {
                win.yaw = startYaw - translation.x * 0.4
                win.tilt = Math.max(-10, Math.min(85, startTilt + translation.y * 0.3))
            }
        }

        WheelHandler {
            onWheel: (wheel) => win.zoomBy(wheel.angleDelta.y > 0 ? 1.1 : 1 / 1.1)
        }

        // The model's own news, in the middle when there is nothing to turn.
        Label {
            objectName: "modelText"
            anchors.centerIn: parent
            width: Math.min(parent.width - win.px(56), win.px(520))
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: win.modelText
            visible: text !== ""
            color: win.dim
            font.family: win.mono
            font.pixelSize: win.px(15)
        }

    }

    // The HUD over the view. Right-to-left languages mirror it; the
    // Translator sets the application's layout direction.
    Item {
        id: hud
        anchors.fill: parent
        anchors.margins: win.px(28)
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        // Corner marks, the same in either direction.
        component Bracket: Item {
            LayoutMirroring.enabled: false
            width: win.px(22)
            height: win.px(22)
            Rectangle { width: parent.width; height: Math.max(1, win.px(2)); color: theme.accent }
            Rectangle { width: Math.max(1, win.px(2)); height: parent.height; color: theme.accent }
        }
        Bracket { anchors.left: parent.left; anchors.top: parent.top; anchors.margins: -win.px(14) }
        Bracket { anchors.right: parent.right; anchors.top: parent.top; anchors.margins: -win.px(14); rotation: 90 }
        Bracket { anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.margins: -win.px(14); rotation: 180 }
        Bracket { anchors.left: parent.left; anchors.bottom: parent.bottom; anchors.margins: -win.px(14); rotation: 270 }

        component Caption: Label {
            color: win.dim
            font.family: win.mono
            font.pixelSize: Math.max(10, win.px(12))
            font.letterSpacing: Math.max(1, win.px(2))
            font.capitalization: Font.AllUppercase
        }

        component Gauge: ColumnLayout {
            id: gauge
            property string caption
            property real value
            property real target
            property real ceiling
            property real barWidth: win.px(190)
            spacing: win.px(2)

            Caption { text: gauge.caption }
            RowLayout {
                spacing: win.px(6)
                Label {
                    // A dash until the printer has said anything.
                    text: backend.state === "" ? "—" : qsTr("%1°").arg(win.number(gauge.value))
                    color: theme.foreground
                    font.family: win.mono
                    font.pixelSize: win.px(34)
                }
                Label {
                    Layout.alignment: Qt.AlignBaseline
                    visible: backend.state !== ""
                    text: gauge.target > 0 ? qsTr("/ %1°").arg(win.number(gauge.target)) : qsTr("/ off")
                    color: win.dim
                    font.family: win.mono
                    font.pixelSize: win.px(16)
                }
            }
            Rectangle {
                Layout.preferredWidth: gauge.barWidth
                Layout.preferredHeight: Math.max(2, win.px(3))
                color: win.faint
                Rectangle {
                    // Full at the target while heating, or against the
                    // hottest it goes when the heater is off.
                    width: parent.width * Math.min(1, gauge.value / (gauge.target > 0 ? gauge.target : gauge.ceiling))
                    height: parent.height
                    color: gauge.target > 0 ? theme.accent : win.dim
                    Behavior on width { NumberAnimation { duration: 400 } }
                }
            }
        }

        // The top band: what the printer is doing, and on what, at the left;
        // the link and the temperatures at the right. It is one layout, so
        // nothing can land on anything else at any size, and a narrow window
        // stacks the two sides.
        GridLayout {
            id: topBand
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            columns: win.narrow ? 1 : 2
            columnSpacing: win.px(24)
            rowSpacing: win.px(20)

            ColumnLayout {
                id: title
                Layout.fillWidth: true
                // Takes what the right side leaves, however long the job's name.
                Layout.preferredWidth: 0
                Layout.alignment: Qt.AlignTop
                spacing: win.px(6)

                Label {
                    objectName: "activity"
                    Layout.fillWidth: true
                    text: win.activity
                    color: backend.state === "FAILED" || backend.connection === "offline" ? win.warning : theme.accent
                    font.family: win.mono
                    font.pixelSize: win.px(win.narrow ? 26 : 34)
                    font.bold: true
                    font.letterSpacing: 1
                    font.capitalization: Font.AllUppercase
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
                Label {
                    objectName: "job"
                    Layout.fillWidth: true
                    text: backend.jobName
                    visible: text !== ""
                    color: theme.foreground
                    font.pixelSize: win.px(22)
                    elide: Text.ElideRight
                }
            }

            ColumnLayout {
                id: side
                Layout.alignment: Qt.AlignTop | (win.narrow ? Qt.AlignLeft : Qt.AlignRight)
                spacing: win.px(18)

                RowLayout {
                    Layout.alignment: win.narrow ? Qt.AlignLeft : Qt.AlignRight
                    spacing: win.px(8)
                    Rectangle {
                        Layout.preferredWidth: win.px(8)
                        Layout.preferredHeight: win.px(8)
                        radius: width / 2
                        color: backend.connection === "online" || backend.connection === "demo" ? theme.accent
                             : backend.connection === "offline" ? win.warning : win.dim
                    }
                    Caption {
                        objectName: "link"
                        // Long news, such as a refused access code, wraps
                        // rather than pushing the temperatures aside.
                        Layout.maximumWidth: win.narrow ? topBand.width - win.px(16) : win.px(300)
                        text: win.linkText
                        wrapMode: Text.Wrap
                    }
                }

                GridLayout {
                    id: gauges
                    readonly property real barWidth: win.narrow ? Math.min(win.px(190), (topBand.width - columnSpacing) / 2)
                                                                : win.px(190)
                    columns: win.narrow ? 2 : 1
                    columnSpacing: win.px(24)
                    rowSpacing: win.px(18)

                    Gauge {
                        objectName: "nozzle"
                        caption: qsTr("Nozzle")
                        value: backend.nozzleTemp
                        target: backend.nozzleTarget
                        ceiling: 300
                        barWidth: gauges.barWidth
                    }
                    Gauge {
                        objectName: "bed"
                        caption: qsTr("Bed")
                        value: backend.bedTemp
                        target: backend.bedTarget
                        ceiling: 110
                        barWidth: gauges.barWidth
                    }
                }
            }
        }

        // How far along.
        ColumnLayout {
            id: progress
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            spacing: win.px(10)

            RowLayout {
                spacing: win.px(18)
                Label {
                    objectName: "percent"
                    text: backend.state === "" ? "—" : qsTr("%1%").arg(win.number(backend.percent))
                    color: theme.foreground
                    font.family: win.mono
                    font.pixelSize: win.px(44)
                    font.bold: true
                }
                Item { Layout.fillWidth: true }
                GridLayout {
                    Layout.alignment: Qt.AlignBottom
                    Layout.bottomMargin: win.px(8)
                    columns: win.narrow ? 1 : 2
                    columnSpacing: win.px(18)
                    rowSpacing: win.px(4)

                Caption {
                    objectName: "layers"
                    Layout.alignment: Qt.AlignRight
                    visible: backend.totalLayers > 0
                    text: qsTr("Layer %1 of %2").arg(win.number(backend.layer)).arg(win.number(backend.totalLayers))
                }
                Caption {
                    objectName: "remaining"
                    Layout.alignment: Qt.AlignRight
                    visible: win.working && backend.remainingMinutes > 0
                    text: backend.remainingMinutes >= 60
                          ? qsTr("%1 h %2 min left").arg(win.number(Math.floor(backend.remainingMinutes / 60)))
                                                    .arg(win.number(backend.remainingMinutes % 60))
                          : qsTr("%1 min left").arg(win.number(backend.remainingMinutes))
                }
                }
            }

            // A bar cut into fifty cells, one per two percent.
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: win.px(10)

                Rectangle {
                    anchors.fill: parent
                    color: win.faint
                }
                Rectangle {
                    objectName: "progressFill"
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: parent.width * Math.max(0, Math.min(100, backend.percent)) / 100
                    color: theme.accent
                    Behavior on width { NumberAnimation { duration: 500; easing.type: Easing.OutCubic } }
                }
                Repeater {
                    model: 49
                    delegate: Rectangle {
                        required property int index
                        x: (parent.width * (index + 1) / 50) - width / 2
                        width: Math.max(1, win.px(2))
                        height: parent.height
                        color: theme.background
                    }
                }
            }
        }
    }

    // The watchdog's word: amber for something that may pass, red for
    // something to act on, with what can be done about it.
    Rectangle {
        id: watchBanner
        objectName: "watchBanner"
        visible: win.alerting
        z: 20
        anchors.top: parent.top
        anchors.topMargin: win.px(10)
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(parent.width - win.px(24), win.px(820))
        height: bannerRow.implicitHeight + win.px(16)
        radius: theme.radius
        color: Qt.tint(theme.background, Qt.alpha(backend.watchLevel === "alert" ? win.warning : (theme.colors.yellow || "#e5c07b"), 0.22))
        border.color: backend.watchLevel === "alert" ? win.warning : (theme.colors.yellow || "#e5c07b")
        border.width: 1

        RowLayout {
            id: bannerRow
            anchors.fill: parent
            anchors.margins: win.px(8)
            spacing: win.px(10)
            Label {
                objectName: "watchText"
                Layout.fillWidth: true
                text: (backend.watchLevel === "alert" ? "⚠  " : "")
                      + backend.watchText(backend.watchReason, backend.watchDetail)
                wrapMode: Text.Wrap
                font.bold: true
                font.pixelSize: win.px(15)
            }
            Button {
                objectName: "pauseButton"
                visible: backend.state === "RUNNING" || backend.state === "PAUSE"
                enabled: backend.connection === "online"
                text: backend.state === "PAUSE" ? qsTr("Resume") : qsTr("Pause")
                Material.roundedScale: theme.radius
                onClicked: backend.state === "PAUSE" ? backend.resumePrint() : backend.pausePrint()
            }
            Button {
                objectName: "abortButton"
                visible: win.canAbort
                text: qsTr("Abort print")
                Material.foreground: win.warning
                Material.roundedScale: theme.radius
                onClicked: abortConfirm.open()
            }
            Button {
                objectName: "dismissButton"
                visible: backend.watchLevel === "alert"
                text: qsTr("Dismiss")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: backend.dismissAlert()
            }
        }
    }

    // Always on screen: is the watchdog watching, and is the chamber light on (the picture check needs it).
    Rectangle {
        id: watchChip
        objectName: "watchChip"
        z: 14
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.rightMargin: win.px(28)
        anchors.bottomMargin: win.px(120)
        width: chipRow.implicitWidth + win.px(20)
        height: chipRow.implicitHeight + win.px(12)
        radius: theme.radius
        color: Qt.tint(theme.background, Qt.alpha(theme.foreground, 0.06))
        border.color: backend.watching ? (theme.colors.green || "#98c379") : win.warning
        border.width: 1
        Row {
            id: chipRow
            anchors.centerIn: parent
            spacing: win.px(16)
            // Watchdog: green while it watches, red when it is off.
            Row {
                spacing: win.px(7)
                Rectangle {
                    objectName: "watchDot"
                    width: win.px(9); height: width; radius: width / 2
                    anchors.verticalCenter: parent.verticalCenter
                    color: backend.watching ? (theme.colors.green || "#98c379") : win.warning
                }
                Label {
                    objectName: "watchChipText"
                    font.pixelSize: win.px(12)
                    color: backend.watching ? theme.foreground : win.dim
                    text: backend.watching ? qsTr("Watchdog on") : qsTr("Watchdog off")
                }
            }
            // Chamber light: yellow when on, grey when off.
            Row {
                spacing: win.px(7)
                Rectangle {
                    objectName: "lightDot"
                    width: win.px(9); height: width; radius: width / 2
                    anchors.verticalCenter: parent.verticalCenter
                    color: backend.chamberLight ? (theme.colors.yellow || "#e5c07b") : win.faint
                    border.width: backend.chamberLight ? 0 : 1
                    border.color: win.dim
                }
                Label {
                    objectName: "lightChipText"
                    font.pixelSize: win.px(12)
                    color: backend.chamberLight ? theme.foreground : win.dim
                    text: backend.chamberLight ? qsTr("Light on") : qsTr("Light off")
                }
            }
        }
    }

    Rectangle {
        id: toastBox
        objectName: "toast"
        visible: win.toast !== ""
        z: 30
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: win.px(150)
        width: toastLabel.implicitWidth + win.px(32)
        height: toastLabel.implicitHeight + win.px(18)
        radius: theme.radius
        color: theme.background
        border.color: win.dim
        Label {
            id: toastLabel
            anchors.centerIn: parent
            font.bold: true
            font.pixelSize: win.px(15)
            text: win.toast
        }
    }

    // The A1's camera, on request, with what the watchdog makes of it.
    Rectangle {
        id: cameraPanel
        objectName: "cameraPanel"
        visible: backend.cameraVisible
        z: 15
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: win.px(28)
        anchors.bottomMargin: win.px(120)
        width: win.px(320)
        height: win.px(224)
        color: "black"
        border.color: win.faint
        Image {
            anchors.fill: parent
            anchors.bottomMargin: win.px(22)
            fillMode: Image.PreserveAspectFit
            cache: false
            source: backend.cameraSerial > 0 ? "image://camera/f" + backend.cameraSerial : ""
        }
        Label {
            anchors.centerIn: parent
            visible: !backend.cameraLive || backend.cameraDark
            width: parent.width - win.px(24)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            color: win.dim
            text: !backend.cameraLive ? qsTr("Waiting for the camera") : qsTr("Chamber light is off: press L")
        }
        Label {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.margins: win.px(4)
            color: win.dim
            font.pixelSize: win.px(11)
            text: (backend.watching ? qsTr("Watchdog on") : qsTr("Watchdog off"))
                  + "  ·  " + qsTr("Picture change %1%").arg(win.number(backend.sceneChange * 100))
        }
    }

    Popup {
        id: abortConfirm
        objectName: "abortConfirm"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: win.warning
            radius: theme.radius
        }
        ColumnLayout {
            spacing: 14
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label { text: qsTr("Abort this print?"); font.bold: true; font.pixelSize: win.px(18) }
            Label { text: qsTr("This stops the job for good. It can't be resumed.") }
            RowLayout {
                spacing: 12
                Button {
                    objectName: "keepButton"
                    text: qsTr("Keep printing")
                    highlighted: true
                    focus: true
                    Material.roundedScale: theme.radius
                    onClicked: abortConfirm.close()
                }
                Button {
                    objectName: "confirmAbortButton"
                    text: qsTr("Abort print")
                    Material.foreground: win.warning
                    Material.roundedScale: theme.radius
                    onClicked: { backend.abortPrint(); abortConfirm.close() }
                }
            }
        }
    }

    Popup {
        id: settings
        objectName: "settings"
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 80, 460)
        modal: true
        focus: true
        padding: 28
        onOpened: hostField.forceActiveFocus()
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || win.faint
            radius: theme.radius
        }

        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: 14
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                text: qsTr("Printer")
                font.pixelSize: 22
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: win.dim
                text: qsTr("On the printer's screen, the network settings show its IP address and access code, and the device page shows its serial number.")
            }
            TextField {
                id: hostField
                objectName: "hostField"
                Layout.fillWidth: true
                placeholderText: qsTr("IP address")
                text: backend.host
                Material.roundedScale: theme.radius
                onAccepted: serialField.forceActiveFocus()
            }
            TextField {
                id: serialField
                objectName: "serialField"
                Layout.fillWidth: true
                placeholderText: qsTr("Serial number")
                text: backend.serial
                Material.roundedScale: theme.radius
                onAccepted: codeField.forceActiveFocus()
            }
            TextField {
                id: codeField
                objectName: "codeField"
                Layout.fillWidth: true
                placeholderText: qsTr("Access code")
                text: backend.accessCode
                echoMode: TextInput.Password
                Material.roundedScale: theme.radius
                onAccepted: if (connectButton.enabled) connectButton.clicked()
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 10

                Button {
                    objectName: "demoButton"
                    text: qsTr("Try the demo")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: {
                        backend.startDemo()
                        settings.close()
                    }
                }
                Item { Layout.fillWidth: true }
                Button {
                    id: connectButton
                    objectName: "connectButton"
                    text: qsTr("Connect")
                    highlighted: true
                    enabled: hostField.text.trim() !== "" && serialField.text.trim() !== "" && codeField.text.trim() !== ""
                    Material.roundedScale: theme.radius
                    onClicked: {
                        backend.connectPrinter(hostField.text, serialField.text, codeField.text)
                        settings.close()
                    }
                    // A highlighted button colors its caption by Material's own
                    // rule, not Material.foreground, so it can't read on every accent.
                    contentItem: Label {
                        text: connectButton.text
                        font: connectButton.font
                        color: connectButton.enabled ? theme.accentForeground : win.dim
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || win.faint
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            // A popup is not an Item and doesn't inherit the window's
            // mirroring, so its content opts in.
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Space", action: qsTr("Pause or resume the turning") },
                    { keys: qsTr("Drag"), action: qsTr("Turn the model") },
                    { keys: "+  −", action: qsTr("Zoom in or out") },
                    { keys: "0", action: qsTr("Reset the view") },
                    { keys: "P", action: qsTr("Pause or resume the print") },
                    { keys: "X", action: qsTr("Abort the print") },
                    { keys: "C", action: qsTr("Show or hide the camera") },
                    { keys: "L", action: qsTr("Turn the chamber light on or off") },
                    { keys: "W", action: qsTr("Turn the watchdog on or off") },
                    { keys: "U", action: qsTr("Copy the link for looking at the camera from your phone") },
                    { keys: "D", action: qsTr("Dismiss an alert") },
                    { keys: "T", action: qsTr("Try an alert") },
                    { keys: "S", action: qsTr("Printer settings") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 72
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
        }
    }
}
