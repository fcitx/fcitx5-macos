import Fcitx
import Logging
import SwiftUI

func getConfig(_ uri: String) -> [String: Any] {
  let data = Data(String(Fcitx.getConfig(uri)).utf8)
  do {
    guard let json = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
      FCITX_ERROR("Unexpected config JSON for \(uri)")
      return ["ERROR": "Failed to get config"]
    }
    return json
  } catch {
    FCITX_ERROR("Failed to parse config JSON for \(uri): \(error)")
    return ["ERROR": "Failed to get config"]
  }
}

func setConfig(_ uri: String, _ option: String, _ value: Any) {
  let object = option.isEmpty ? value : [option: value]
  // JSONSerialization raises an Objective-C exception for a non-container
  // top-level object, which Swift cannot catch.
  guard JSONSerialization.isValidJSONObject(object) else {
    FCITX_ERROR("Invalid config object for \(uri)/\(option)")
    return
  }
  do {
    let data = try JSONSerialization.data(withJSONObject: object)
    Fcitx.setConfig(uri, String(decoding: data, as: UTF8.self))
  } catch {
    FCITX_ERROR("Failed to encode config for \(uri)/\(option): \(error)")
  }
}

func extractValue(_ config: [String: Any], reset: Bool) -> Any {
  if reset, let defaultValue = config["DefaultValue"] {
    return defaultValue
  }
  if !reset, let value = config["Value"] {
    return value
  }
  if let children = config["Children"] as? [[String: Any]] {
    var value = [String: Any]()
    for child in children {
      if let option = child["Option"] as? String {
        value[option] = extractValue(child, reset: reset)
      }
    }
    return value
  }
  return ""
}

@MainActor
class ConfigManager: ObservableObject {
  @Published var uri = "" {
    didSet {
      reload()
    }
  }
  @Published var index: Int? {
    didSet {
      reload()
    }
  }
  @Published var config = [String: Any]()
  @Published var value: Any = [:]
  @Published var error: String?
  @Published var undoStack = [Any]()
  @Published var redoStack = [Any]()

  private func save(_ value: Any) {
    self.value = value
    if index == nil {
      setConfig(uri, "", value)
    } else {
      setConfig(uri, config["Option"] as? String ?? "", value)
    }
  }

  func set(_ value: Any) {
    undoStack.append(self.value)
    redoStack.removeAll()
    save(value)
  }

  func undo() {
    guard let lastState = undoStack.popLast() else {
      return
    }
    redoStack.append(self.value)
    save(lastState)
  }

  func redo() {
    guard let nextState = redoStack.popLast() else {
      return
    }
    undoStack.append(self.value)
    save(nextState)
  }

  func reset() {
    guard error == nil, !config.isEmpty else {
      return
    }
    set(extractValue(self.config, reset: true))
  }

  func reload() {
    undoStack.removeAll()
    redoStack.removeAll()
    if uri.isEmpty {
      return
    }
    let config: [String: Any] = getConfig(uri)
    if let error = config["ERROR"] as? String {
      self.config = [:]
      self.value = [:]
      self.error = error
    } else {
      if let index = index, let children = config["Children"] as? [[String: Any]],
        index >= 0 && index < children.count
      {
        self.config = children[index]
      } else {
        self.config = config
      }
      self.value = extractValue(self.config, reset: false)
      self.error = nil
    }
  }
}
