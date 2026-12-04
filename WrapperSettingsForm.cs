using System.Globalization;
using System.Text.Json.Nodes;

namespace BrawlStacksEditor;

internal sealed class WrapperSettingsForm : Form
{
    private const string CustomTextureResolutionsKey = "gImgdCustomTextureResolutions";
    private const string NajiaPredictionKey = "gImgdNajiaPredictionMs";
    private const string CustomCursorEnabledKey = "gCustomCursorEnabled";

    private readonly Dictionary<string, CheckBox> _toggles = new(StringComparer.Ordinal)
    {
        ["gDebugConsoleEnabled"] = new()
        {
            Text = "Enable debug console",
            Appearance = Appearance.Button,
            AutoSize = true,
        },
        ["gMOBASkillDebugOutputEnabled"] = new()
        {
            Text = "Enable MOBA skill debug output",
            Appearance = Appearance.Button,
            AutoSize = true,
        },
        ["gImgdMatchDebugOutputEnabled"] = new()
        {
            Text = "Enable image matching debug output",
            Appearance = Appearance.Button,
            AutoSize = true,
        },
        [CustomCursorEnabledKey] = new()
        {
            Text = "Enable custom cursors",
            AutoSize = true,
        },
        ["gSuppressEmulatorMouseWheel"] = new()
        {
            Text = "Disable mouse wheel gestures in the emulator",
            AutoSize = true,
        },
        ["gDpadFullDeflectionEnabled"] = new()
        {
            Text = "Keep D-pad fully deflected while turning",
            AutoSize = true,
        },
    };
    private readonly JsonObject _document;
    private readonly string _packageName;
    private readonly Dictionary<string, TextBox> _editors = new(StringComparer.Ordinal);

    internal WrapperSettingsForm(JsonObject document, string packageName)
    {
        _document = document;
        _packageName = string.IsNullOrWhiteSpace(packageName)
            ? ConfigDefinitions.DefaultPackage
            : packageName.Trim();
        InitializeComponent();
        LoadValues();
    }

    private void InitializeComponent()
    {
        Text = "Wrapper Settings";
        StartPosition = FormStartPosition.CenterParent;
        MinimumSize = new Size(500, 400);
        ClientSize = new Size(560, 520);
        ShowInTaskbar = false;
        TableLayoutPanel root = new()
        {
            Dock = DockStyle.Fill,
            ColumnCount = 1,
            RowCount = 2,
            Padding = new Padding(12),
        };
        root.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        Controls.Add(root);

        TableLayoutPanel fields = new()
        {
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            ColumnCount = 2,
            RowCount = 0,
            Dock = DockStyle.Top,
        };
        fields.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        fields.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));

        foreach ((string name, CheckBox toggle) in _toggles)
        {
            if (name != CustomCursorEnabledKey)
                AddToggle(fields, toggle);
        }

        AddEditor(fields, NajiaPredictionKey, label: "Najia color-match prediction lead (ms)");
        Label predictionHelp = new()
        {
            Text = "0 disables prediction. Maximum lead is 200 ms.",
            AutoSize = true,
        };
        int predictionHelpRow = fields.RowCount++;
        fields.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        fields.Controls.Add(predictionHelp, 0, predictionHelpRow);
        fields.SetColumnSpan(predictionHelp, 2);

        foreach (WrapperSettingDefinition definition in ConfigDefinitions.WrapperSettings)
        {
            if (_toggles.ContainsKey(definition.Name) || IsNajiaPredictionSetting(definition.Name))
                continue;

            AddEditor(fields, definition.Name);
        }

        AddEditor(fields, CustomTextureResolutionsKey, label: "Custom image matching resolutions");
        AddToggle(fields, _toggles[CustomCursorEnabledKey]);
        foreach (WrapperStringSettingDefinition definition in ConfigDefinitions.WrapperStringSettings)
        {
            if (definition.Name != CustomTextureResolutionsKey)
                AddEditor(fields, definition.Name, browseForCursorFile: true);
        }

        Panel scrollPanel = new()
        {
            Dock = DockStyle.Fill,
            AutoScroll = true,
        };
        scrollPanel.Controls.Add(fields);
        root.Controls.Add(scrollPanel, 0, 0);

        FlowLayoutPanel buttons = new()
        {
            AutoSize = true,
            Dock = DockStyle.Fill,
            FlowDirection = FlowDirection.RightToLeft,
            WrapContents = false,
            Margin = new Padding(0, 12, 0, 0),
        };

        Button cancelButton = new()
        {
            Text = "Cancel",
            AutoSize = true,
            DialogResult = DialogResult.Cancel,
        };
        Button applyButton = new()
        {
            Text = "Apply",
            AutoSize = true,
            Margin = new Padding(8, 0, 0, 0),
        };
        Button probeFeetButton = new()
        {
            Text = "TextureCRC...",
            AutoSize = true,
            Margin = new Padding(8, 0, 0, 0),
        };
        applyButton.Click += (_, _) => ApplyValues();
        probeFeetButton.Click += (_, _) => OpenTextureCrcUpdate();
        buttons.Controls.Add(cancelButton);
        buttons.Controls.Add(applyButton);
        buttons.Controls.Add(probeFeetButton);
        root.Controls.Add(buttons, 0, 1);

        AcceptButton = applyButton;
        CancelButton = cancelButton;
    }

    private static void AddToggle(TableLayoutPanel fields, CheckBox toggle)
    {
        int row = fields.RowCount++;
        fields.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        fields.Controls.Add(toggle, 0, row);
        fields.SetColumnSpan(toggle, 2);
    }

    private void AddEditor(TableLayoutPanel fields, string name, bool browseForCursorFile = false, string? label = null)
    {
        int row = fields.RowCount++;
        fields.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        fields.Controls.Add(
            new Label
            {
                Text = label ?? name,
                AutoSize = true,
                Anchor = AnchorStyles.Left,
                Margin = new Padding(0, 8, 12, 0),
            },
            0,
            row);

        TextBox editor = new()
        {
            Dock = DockStyle.Top,
            Margin = new Padding(0, 4, 0, 0),
        };

        if (browseForCursorFile)
        {
            TableLayoutPanel pathControls = new()
            {
                AutoSize = true,
                AutoSizeMode = AutoSizeMode.GrowAndShrink,
                ColumnCount = 2,
                Dock = DockStyle.Top,
                Margin = new Padding(0, 4, 0, 0),
            };
            pathControls.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            pathControls.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));

            editor.Margin = new Padding(0);
            Button browseButton = new()
            {
                Text = "...",
                AutoSize = true,
                Margin = new Padding(6, 0, 0, 0),
            };
            browseButton.Click += (_, _) => BrowseForCursorFile(editor);

            pathControls.Controls.Add(editor, 0, 0);
            pathControls.Controls.Add(browseButton, 1, 0);
            fields.Controls.Add(pathControls, 1, row);
        }
        else
        {
            fields.Controls.Add(editor, 1, row);
        }

        _editors[name] = editor;
        if (name == CustomTextureResolutionsKey)
        {
            int helpRow = fields.RowCount++;
            fields.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            Label help = new()
            {
                Text = "Enter width x height pairs separated by commas, or leave blank.\n" +
                       "Atlas size follows instance RAM (4096 at 8 GB or more, 2048 below).",
                AutoSize = true,
            };
            fields.Controls.Add(help, 0, helpRow);
            fields.SetColumnSpan(help, 2);
        }
    }

    private void BrowseForCursorFile(TextBox editor)
    {
        using OpenFileDialog dialog = new()
        {
            Title = "Select Cursor File",
            Filter = "Cursor files (*.cur;*.ani)|*.cur;*.ani|All files (*.*)|*.*",
            CheckFileExists = true,
            Multiselect = false,
        };

        string currentPath = editor.Text.Trim();
        if (!string.IsNullOrWhiteSpace(currentPath))
        {
            string? directory = Path.GetDirectoryName(currentPath);
            if (!string.IsNullOrWhiteSpace(directory) && Directory.Exists(directory))
            {
                dialog.InitialDirectory = directory;
            }

            dialog.FileName = Path.GetFileName(currentPath);
        }

        if (dialog.ShowDialog(this) == DialogResult.OK)
        {
            editor.Text = dialog.FileName;
        }
    }

    private void LoadValues()
    {
        IReadOnlyDictionary<string, double> values = ConfigService.ReadWrapperSettings(_document);
        foreach (WrapperSettingDefinition definition in ConfigDefinitions.WrapperSettings)
        {
            if (_toggles.TryGetValue(definition.Name, out CheckBox? toggle))
            {
                toggle.Checked = values[definition.Name] != 0.0;
                continue;
            }

            double value = values[definition.Name];
            if (IsNajiaPredictionSetting(definition.Name))
            {
                value = double.IsFinite(value) ? Math.Truncate(Math.Clamp(value, 0, 200)) : definition.DefaultValue;
            }
            _editors[definition.Name].Text = ConfigDefinitions.FormatDouble(value);
        }

        IReadOnlyDictionary<string, string> stringValues = ConfigService.ReadWrapperStringSettings(_document);
        foreach (WrapperStringSettingDefinition definition in ConfigDefinitions.WrapperStringSettings)
        {
            _editors[definition.Name].Text = stringValues[definition.Name];
        }
    }

    private void ApplyValues()
    {
        Dictionary<string, double> values = new(StringComparer.Ordinal);
        Dictionary<string, string> stringValues = new(StringComparer.Ordinal);
        foreach (WrapperSettingDefinition definition in ConfigDefinitions.WrapperSettings)
        {
            if (_toggles.TryGetValue(definition.Name, out CheckBox? toggle))
            {
                values[definition.Name] = toggle.Checked ? 1.0 : 0.0;
                continue;
            }

            string text = _editors[definition.Name].Text.Trim();
            if (IsNajiaPredictionSetting(definition.Name))
            {
                if (!ConfigService.TryParseInteger(text, out int lead) || lead is < 0 or > 200)
                {
                    MessageBox.Show(this, "Enter a whole number from 0 to 200 ms.",
                        "Invalid Najia Prediction Lead", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    _editors[definition.Name].Focus();
                    return;
                }
                values[definition.Name] = lead;
                continue;
            }
            values[definition.Name] = ConfigService.TryParseDouble(text, out double parsed) && double.IsFinite(parsed)
                ? parsed
                : definition.DefaultValue;
        }

        foreach (WrapperStringSettingDefinition definition in ConfigDefinitions.WrapperStringSettings)
        {
            stringValues[definition.Name] = _editors[definition.Name].Text.Trim();
        }

        string resolutions = stringValues[CustomTextureResolutionsKey];
        List<string> normalized = [];
        foreach (string resolution in resolutions.Length == 0 ? Array.Empty<string>() : resolutions.Split(','))
        {
            string[] dimensions = resolution.Split(['x', 'X', '×'], StringSplitOptions.TrimEntries);
            if (dimensions.Length != 2 ||
                !int.TryParse(dimensions[0], NumberStyles.None, CultureInfo.InvariantCulture, out int width) ||
                !int.TryParse(dimensions[1], NumberStyles.None, CultureInfo.InvariantCulture, out int height) ||
                width <= 0 || height <= 0 || (width == height && width is 2048 or 4096))
            {
                MessageBox.Show(this,
                    "Enter positive width x height pairs, such as 430x766, separated by commas. " +
                    "BlueStacks RAM selects the 2048x2048 or 4096x4096 atlas automatically.",
                    "Invalid image matching resolution", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                _editors[CustomTextureResolutionsKey].Focus();
                return;
            }

            normalized.Add(FormattableString.Invariant($"{width}x{height}"));
        }
        stringValues[CustomTextureResolutionsKey] = string.Join(", ", normalized.Distinct());

        ConfigService.ApplyWrapperSettings(_document, values);
        ConfigService.ApplyWrapperStringSettings(_document, stringValues);
        DialogResult = DialogResult.OK;
        Close();
    }

    private static bool IsNajiaPredictionSetting(string name) =>
        name == NajiaPredictionKey;

    private void OpenTextureCrcUpdate()
    {
        using TextureCrcUpdateForm dialog = new(_packageName);
        dialog.ShowDialog(this);
    }
}
