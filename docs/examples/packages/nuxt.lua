-- devsweep-package {"format":1,"id":"nuxt","name":"Nuxt output","version":"1.1.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = "nuxt",
  name = "Nuxt output",
  version = "1.1.0",
  incremental = true,
  markers = {"nuxt.config.ts", "tsconfig.json"},
  parameters = {folder = ".nuxt"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["nuxt.config.ts"] and d.files["tsconfig.json"] then
      return {label = "Nuxt output", classification = "Generated site", score = 60}
    end
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {}, files = {["tsconfig.json"] = true}}
    if detect(sample, params) then return false end
    sample.parent_files["nuxt.config.ts"] = true
    return detect(sample, params).score == 60
  end
}
