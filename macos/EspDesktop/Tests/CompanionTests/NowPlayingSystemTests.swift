import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers
import XCTest
@testable import Companion

// The macOS side of Music: album-art encoding and finding the bundled adapter.
final class NowPlayingSystemTests: XCTestCase {
    private func image(width: Int, height: Int, type: UTType = .png, alpha: Bool = true) throws -> Data {
        let context = try XCTUnwrap(CGContext(
            data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
            space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: (alpha ? CGImageAlphaInfo.premultipliedLast : CGImageAlphaInfo.noneSkipLast).rawValue))
        context.setFillColor(CGColor(red: 1, green: 0, blue: 0, alpha: alpha ? 0.5 : 1))
        context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        context.setFillColor(CGColor(red: 0, green: 0, blue: 1, alpha: 1))
        context.fill(CGRect(x: width / 4, y: height / 4, width: width / 2, height: height / 2))
        let cgImage = try XCTUnwrap(context.makeImage())
        let output = NSMutableData()
        let destination = try XCTUnwrap(CGImageDestinationCreateWithData(output as CFMutableData, type.identifier as CFString, 1, nil))
        CGImageDestinationAddImage(destination, cgImage, nil)
        XCTAssertTrue(CGImageDestinationFinalize(destination))
        return output as Data
    }

    func testCoverBecomesASquareBaselineJPEGOfTheRequestedSide() throws {
        let cover = try XCTUnwrap(NowPlayingArtworkEncoder.jpeg(
            from: try image(width: 640, height: 360), side: 220, maximumBytes: 262_144))
        XCTAssertEqual(Array(cover.jpeg.prefix(2)), [0xFF, 0xD8])
        XCTAssertEqual(Array(cover.jpeg.suffix(2)), [0xFF, 0xD9])
        XCTAssertEqual(cover.sha256, NowPlayingArtworkEncoder.sha256(cover.jpeg))
        let source = try XCTUnwrap(CGImageSourceCreateWithData(cover.jpeg as CFData, nil))
        let properties = try XCTUnwrap(CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any])
        XCTAssertEqual(properties[kCGImagePropertyPixelWidth] as? Int, 220)
        XCTAssertEqual(properties[kCGImagePropertyPixelHeight] as? Int, 220)
        let jfif = properties[kCGImagePropertyJFIFDictionary] as? [CFString: Any]
        XCTAssertNotEqual(jfif?[kCGImagePropertyJFIFIsProgressive] as? Bool, true)
    }

    func testCoverRespectsTheByteLimitAndRejectsJunk() throws {
        let data = try image(width: 800, height: 800, type: .jpeg, alpha: false)
        XCTAssertNil(NowPlayingArtworkEncoder.jpeg(from: data, side: 480, maximumBytes: 20))
        XCTAssertNil(NowPlayingArtworkEncoder.jpeg(from: data, side: 30, maximumBytes: 262_144))
        XCTAssertNil(NowPlayingArtworkEncoder.jpeg(from: Data("not an image".utf8), side: 220, maximumBytes: 262_144))
        let small = try XCTUnwrap(NowPlayingArtworkEncoder.jpeg(from: data, side: 480, maximumBytes: 40_000))
        XCTAssertLessThanOrEqual(small.jpeg.count, 40_000)
    }

    @MainActor
    func testArtworkCacheEncodesEachCoverOncePerSize() throws {
        let cache = NowPlayingArtworkCache()
        let data = try image(width: 100, height: 100)
        let track = NowPlayingTrack(applicationIdentifier: "com.apple.Music", applicationName: "Apple Music",
                                    title: "Song", isPlaying: true, artworkKey: "k", artworkData: data)
        let first = cache.artwork(for: track, side: 120, maximumBytes: 262_144)
        XCTAssertNotNil(first)
        XCTAssertEqual(cache.artwork(for: track, side: 120, maximumBytes: 262_144), first)
        XCTAssertNotEqual(cache.artwork(for: track, side: 220, maximumBytes: 262_144), first)
        var noCover = track
        noCover.artworkData = nil
        XCTAssertNil(cache.artwork(for: noCover, side: 120, maximumBytes: 262_144))
    }

    func testFindsTheAdapterFromTheDevelopmentDirectory() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let framework = root.appendingPathComponent("MediaRemoteAdapter.framework", isDirectory: true)
        try FileManager.default.createDirectory(at: framework, withIntermediateDirectories: true)
        try Data().write(to: framework.appendingPathComponent("MediaRemoteAdapter"))
        try Data("#!/usr/bin/perl\n".utf8).write(to: root.appendingPathComponent("mediaremote-adapter.pl"))

        let bundle = Bundle(for: NowPlayingSystemTests.self)
        XCTAssertNil(MediaRemoteAdapterFiles.locate(bundle: bundle, environment: [:]))
        XCTAssertNil(MediaRemoteAdapterFiles.locate(bundle: bundle,
                                                    environment: ["ESPDESKTOP_MEDIAREMOTE_ADAPTER_DIR": "relative"]))
        let files = try XCTUnwrap(MediaRemoteAdapterFiles.locate(
            bundle: bundle, environment: ["ESPDESKTOP_MEDIAREMOTE_ADAPTER_DIR": root.path]))
        XCTAssertNil(files.testClient)
        XCTAssertEqual(files.arguments(["stream"]), [files.script.path, files.framework.path, "stream"])
    }
}
