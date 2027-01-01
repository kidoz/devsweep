-- devsweep-package {"format":1,"id":"swiftpm","name":"SwiftPM build","version":"1.1.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = "swiftpm",
  name = "SwiftPM build",
  version = "1.1.0",
  incremental = true,
  markers = {"Package.swift", "build.db"},
  parameters = {folder = ".build"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["Package.swift"] and d.files["build.db"] then
      return {label = "SwiftPM build", classification = "Build output", score = 60}
    end
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {}, files = {["build.db"] = true}}
    if detect(sample, params) then return false end
    sample.parent_files["Package.swift"] = true
    return detect(sample, params).score == 60
  end
}
