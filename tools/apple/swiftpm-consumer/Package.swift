// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "LuxConsumer",
    platforms: [
        .iOS(.v17),
        .tvOS(.v17)
    ],
    products: [
        .library(name: "LuxConsumer", targets: ["LuxConsumer"])
    ],
    dependencies: [],
    targets: [
        .binaryTarget(name: "Lux", path: "Frameworks/Lux.xcframework"),
        .target(name: "LuxConsumer", dependencies: ["Lux"]),
        .testTarget(name: "LuxConsumerTests", dependencies: ["LuxConsumer", "Lux"])
    ]
)
