import Logging
import SwiftUI

private struct PackageJSON: Decodable {
  let license: String?
}

struct JsPluginView: OptionViewProtocol {
  let data: [String: Any]
  @Binding var value: Any

  private var availablePlugins: [String] {
    var plugins = [String]()
    for fileName in getFileNamesWithExtension(jsPluginDir.localPath()) {
      let url = jsPluginDir.appendingPathComponent(fileName)
      if !url.isDirectory {
        continue
      }
      let packageJsonURL = url.appendingPathComponent("package.json")
      if let json = readJSON(packageJsonURL, as: PackageJSON.self) {
        if let license = json.license, license.hasPrefix("GPL-3.0") {
          plugins.append(fileName)
        } else {
          FCITX_WARN("Rejecting plugin \(fileName) which is not GPLv3")
        }
      }
    }
    return plugins
  }

  var body: some View {
    Picker(
      "",
      selection: Binding(
        get: { value as? String ?? "" },
        set: {
          if $0 != value as? String {  // Avoid unnecessary setConfig if select the same.
            value = $0
          }
        }
      )
    ) {
      ForEach(availablePlugins, id: \.self) { plugin in
        Text(plugin)
      }
    }
  }
}
