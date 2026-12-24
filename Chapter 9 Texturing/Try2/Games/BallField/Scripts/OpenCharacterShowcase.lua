return {
    OnEvent = function(self, name, payload, sender)
        if name ~= "OnClick" or sender ~= self.entity then
            return
        end
        local accepted, message = Scene.Load("Scenes/CharacterShowcase.json")
        if not accepted then
            Log("Scene load rejected: " .. message)
        end
    end
}
