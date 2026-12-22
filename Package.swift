// swift-tools-version:5.9
import PackageDescription

// libusb from Homebrew (Apple Silicon: /opt/homebrew, Intel: /usr/local)
let usbFlags = ["-I/opt/homebrew/include/libusb-1.0", "-I/usr/local/include/libusb-1.0"]
let usbLink = ["-L/opt/homebrew/lib", "-L/usr/local/lib"]

let package = Package(
    name: "Scopelet",
    platforms: [.macOS(.v13)],
    products: [
        .executable(name: "Scopelet", targets: ["ScopeApp"]),
        .executable(name: "isdsctl", targets: ["isdsctl"]),
    ],
    targets: [
        .target(
            name: "CIsds",
            path: "core",
            publicHeadersPath: ".",
            cSettings: [.unsafeFlags(usbFlags)],
            linkerSettings: [.unsafeFlags(usbLink), .linkedLibrary("usb-1.0")]
        ),
        .executableTarget(name: "isdsctl", dependencies: ["CIsds"], path: "cli"),
        .executableTarget(name: "ScopeApp", dependencies: ["CIsds"], path: "app/Sources/ScopeApp"),
    ]
)
