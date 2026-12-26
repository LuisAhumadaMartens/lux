public enum LuxThemeSeverity: String, Sendable, Equatable, Decodable {
    case warning
    case error
}

public enum LuxThemeOperation: String, Sendable, Equatable, Decodable {
    case registration
    case selection
}

public struct LuxThemeDiagnostic: Sendable, Equatable, Decodable {
    public let severity: LuxThemeSeverity
    public let rule: String
    public let file: String
    public let member: String
    public let message: String
}

public struct LuxThemeReport: Sendable, Equatable, Decodable {
    public let operation: LuxThemeOperation
    public let registered: Bool?
    public let version: String?
    public let applied: Bool
    public let id: String
    public let diagnostics: [LuxThemeDiagnostic]
}
