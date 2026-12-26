using System.Text;
using Avalonia.Controls;
using Avalonia.Interactivity;

namespace ParaSeal.Desktop.Features.Archives;

public sealed partial class PasswordWindow : Window
{
    public PasswordWindow() : this(false) { }

    internal PasswordWindow(bool encrypt)
    {
        InitializeComponent();
        Title = encrypt ? "Encrypt file" : "Decrypt archive";
        Heading.Text = Title;
        SubmitButton.Content = encrypt ? "Encrypt" : "Decrypt";
        ConfirmationArea.IsVisible = encrypt;
        Opened += (_, _) => PasswordInput.Focus();
        Closed += (_, _) =>
        {
            PasswordInput.Text = "";
            ConfirmationInput.Text = "";
        };
    }

    private void Submit(object? sender, RoutedEventArgs e)
    {
        string password = PasswordInput.Text ?? "";
        if (password.Length == 0 || Encoding.UTF8.GetByteCount(password) > 1024)
        {
            ValidationText.Text = "Enter a password between 1 and 1,024 UTF-8 bytes.";
            return;
        }
        if (ConfirmationArea.IsVisible && password != ConfirmationInput.Text)
        {
            ValidationText.Text = "The two passwords differ.";
            return;
        }
        Close(password);
    }

    private void Cancel(object? sender, RoutedEventArgs e) => Close(null);
}
