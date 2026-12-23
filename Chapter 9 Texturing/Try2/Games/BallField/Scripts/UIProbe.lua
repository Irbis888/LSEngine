return {
    OnInit = function(self)
        self.clickCount = 0
        self.label = assert(UI.FindByName("ballfield-ui-label"))
        UI.Subscribe(self.entity)
    end,
    OnEvent = function(self, name, payload, sender)
        if name ~= "OnClick" or sender ~= self.entity then
            return
        end
        self.clickCount = self.clickCount + 1
        UI.SetText(self.label, "Нажатий: " .. self.clickCount)
        Log("UI_PROBE_CLICK", self.clickCount)
    end
}
