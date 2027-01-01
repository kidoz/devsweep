return {
  api_version = 1,
  incremental = true,
  markers = {"package.json", "svelte.config.js", "generated", "types"},
  detect = function(d)
    if d.name == ".svelte-kit" and d.parent_files["package.json"]
        and d.parent_files["svelte.config.js"] and d.dirs.generated and d.dirs.types then
      return "SvelteKit"
    end
  end
}
