import Foundation
import Network
import XCTest

final class ClipServer: Sendable {
    private let listener: NWListener
    private let clip: Data
    private let captions: Data
    private let queue = DispatchQueue(label: "cat.lux.tests.clip-server")

    init(clip: Data, captions: Data = Data()) throws {
        let parameters = NWParameters.tcp
        parameters.requiredLocalEndpoint = .hostPort(host: "127.0.0.1", port: .any)
        listener = try NWListener(using: parameters)
        self.clip = clip
        self.captions = captions
    }

    func start() async throws -> String {
        let clip = clip
        let captions = captions
        let queue = queue
        listener.newConnectionHandler = { connection in
            connection.start(queue: queue)
            Self.receive(on: connection, buffered: Data(), clip: clip, captions: captions)
        }
        let listener = listener
        try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, any Error>) in
            listener.stateUpdateHandler = { state in
                switch state {
                case .ready:
                    listener.stateUpdateHandler = nil
                    continuation.resume()
                case .failed(let error):
                    listener.stateUpdateHandler = nil
                    continuation.resume(throwing: error)
                default:
                    break
                }
            }
            listener.start(queue: queue)
        }
        let port = try XCTUnwrap(listener.port)
        return "http://127.0.0.1:\(port.rawValue)/clip.mp4"
    }

    func stop() {
        listener.cancel()
    }

    private static func receive(on connection: NWConnection, buffered: Data, clip: Data, captions: Data) {
        connection.receive(minimumIncompleteLength: 1, maximumLength: 65536) { data, _, complete, error in
            var request = buffered
            request.append(data ?? Data())
            if request.range(of: Data("\r\n\r\n".utf8)) != nil {
                let text = String(decoding: request, as: UTF8.self)
                respond(on: connection, to: text, clip: text.hasPrefix("GET /captions.vtt ") ? captions : clip)
            } else if complete || error != nil {
                connection.cancel()
            } else {
                receive(on: connection, buffered: request, clip: clip, captions: captions)
            }
        }
    }

    private static func respond(on connection: NWConnection, to request: String, clip: Data) {
        let lines = request.lowercased().components(separatedBy: "\r\n")
        var body = clip
        var head = "HTTP/1.1 200 OK\r\n"
        if let range = lines.first(where: { $0.hasPrefix("range: bytes=") }) {
            let bounds = range.dropFirst("range: bytes=".count).split(separator: "-", omittingEmptySubsequences: false)
            let first = bounds.first.flatMap { Int($0) } ?? 0
            let last = min(bounds.dropFirst().first.flatMap { Int($0) } ?? clip.count - 1, clip.count - 1)
            if first <= last {
                body = clip.subdata(in: first..<(last + 1))
                head = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes \(first)-\(last)/\(clip.count)\r\n"
            } else {
                body = Data()
                head = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */\(clip.count)\r\n"
            }
        }
        head += "Content-Type: video/mp4\r\nAccept-Ranges: bytes\r\n"
        head += "Content-Length: \(body.count)\r\nConnection: close\r\n\r\n"
        var response = Data(head.utf8)
        if !request.hasPrefix("HEAD ") {
            response.append(body)
        }
        connection.send(content: response, completion: .contentProcessed { _ in connection.cancel() })
    }
}
