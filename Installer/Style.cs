// How check boxes, lists, sliders and scroll bars look in the programs of Octa: square, black and white, orange where it
// matters. Used by the setup program and by Octa Network.
using System.Windows;
using System.Windows.Markup;

namespace Octa
{

static class Look
{
	// Put into the resources of a window; everything in it takes the look by itself.
	public static ResourceDictionary Load()
	{
		return (ResourceDictionary)XamlReader.Parse(Text);
	}

	const string Text = @"
<ResourceDictionary xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' xmlns:x='http://schemas.microsoft.com/winfx/2006/xaml'>
	<SolidColorBrush x:Key='Ink' Color='#0b0b0b'/>
	<SolidColorBrush x:Key='Card' Color='#171717'/>
	<SolidColorBrush x:Key='Edge' Color='#3a3a38'/>
	<SolidColorBrush x:Key='Quiet' Color='#b4b4b0'/>
	<SolidColorBrush x:Key='Hot' Color='#ff4d00'/>

	<Style TargetType='CheckBox'>
		<Setter Property='Foreground' Value='White'/>
		<Setter Property='Cursor' Value='Hand'/>
		<Setter Property='FocusVisualStyle' Value='{x:Null}'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='CheckBox'>
					<Grid Background='Transparent'>
						<Grid.ColumnDefinitions>
							<ColumnDefinition Width='Auto'/>
							<ColumnDefinition Width='*'/>
						</Grid.ColumnDefinitions>
						<Border x:Name='box' Width='18' Height='18' BorderThickness='1' BorderBrush='#6a6a66' Background='{StaticResource Ink}' VerticalAlignment='Center'>
							<Path x:Name='mark' Data='M 3.5,8.5 L 6.8,11.8 L 12.8,4.8' Stroke='White' StrokeThickness='2' StrokeStartLineCap='Square' StrokeEndLineCap='Square' Visibility='Collapsed'/>
						</Border>
						<ContentPresenter Grid.Column='1' Margin='10,0,0,1' VerticalAlignment='Center' RecognizesAccessKey='False'/>
					</Grid>
					<ControlTemplate.Triggers>
						<Trigger Property='IsChecked' Value='True'>
							<Setter TargetName='mark' Property='Visibility' Value='Visible'/>
							<Setter TargetName='box' Property='Background' Value='{StaticResource Hot}'/>
							<Setter TargetName='box' Property='BorderBrush' Value='{StaticResource Hot}'/>
						</Trigger>
						<Trigger Property='IsMouseOver' Value='True'>
							<Setter TargetName='box' Property='BorderBrush' Value='White'/>
						</Trigger>
						<Trigger Property='IsKeyboardFocused' Value='True'>
							<Setter TargetName='box' Property='BorderBrush' Value='White'/>
						</Trigger>
						<Trigger Property='IsEnabled' Value='False'>
							<Setter TargetName='box' Property='Opacity' Value='0.4'/>
						</Trigger>
					</ControlTemplate.Triggers>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>

	<Style TargetType='ComboBoxItem'>
		<Setter Property='Foreground' Value='White'/>
		<Setter Property='Cursor' Value='Hand'/>
		<Setter Property='FocusVisualStyle' Value='{x:Null}'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='ComboBoxItem'>
					<Border x:Name='row' Background='Transparent' Padding='10,5,10,6'>
						<ContentPresenter/>
					</Border>
					<ControlTemplate.Triggers>
						<Trigger Property='IsSelected' Value='True'>
							<Setter Property='Foreground' Value='{StaticResource Hot}'/>
						</Trigger>
						<Trigger Property='IsHighlighted' Value='True'>
							<Setter TargetName='row' Property='Background' Value='{StaticResource Hot}'/>
							<Setter Property='Foreground' Value='White'/>
						</Trigger>
					</ControlTemplate.Triggers>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>

	<Style TargetType='ComboBox'>
		<Setter Property='Foreground' Value='White'/>
		<Setter Property='Cursor' Value='Hand'/>
		<Setter Property='FocusVisualStyle' Value='{x:Null}'/>
		<Setter Property='MaxDropDownHeight' Value='260'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='ComboBox'>
					<Grid>
						<ToggleButton Focusable='False' ClickMode='Press' IsChecked='{Binding IsDropDownOpen, Mode=TwoWay, RelativeSource={RelativeSource TemplatedParent}}'>
							<ToggleButton.Template>
								<ControlTemplate TargetType='ToggleButton'>
									<Border x:Name='frame' Background='{StaticResource Ink}' BorderBrush='{StaticResource Edge}' BorderThickness='1'>
										<Path x:Name='arrow' Data='M 0,0 L 4,4 L 8,0' Stroke='{StaticResource Quiet}' StrokeThickness='1.5' HorizontalAlignment='Right' VerticalAlignment='Center' Margin='0,1,10,0'/>
									</Border>
									<ControlTemplate.Triggers>
										<Trigger Property='IsMouseOver' Value='True'>
											<Setter TargetName='frame' Property='BorderBrush' Value='White'/>
											<Setter TargetName='arrow' Property='Stroke' Value='White'/>
										</Trigger>
										<Trigger Property='IsChecked' Value='True'>
											<Setter TargetName='frame' Property='BorderBrush' Value='{StaticResource Hot}'/>
											<Setter TargetName='arrow' Property='Stroke' Value='{StaticResource Hot}'/>
											<Setter TargetName='arrow' Property='Data' Value='M 0,4 L 4,0 L 8,4'/>
										</Trigger>
									</ControlTemplate.Triggers>
								</ControlTemplate>
							</ToggleButton.Template>
						</ToggleButton>
						<ContentPresenter Content='{TemplateBinding SelectionBoxItem}' Margin='10,5,26,6' VerticalAlignment='Center' IsHitTestVisible='False'/>
						<Popup x:Name='PART_Popup' IsOpen='{TemplateBinding IsDropDownOpen}' Placement='Bottom' AllowsTransparency='True' Focusable='False' VerticalOffset='-1'>
							<Border Background='{StaticResource Card}' BorderBrush='{StaticResource Hot}' BorderThickness='1' MinWidth='{TemplateBinding ActualWidth}' MaxHeight='{TemplateBinding MaxDropDownHeight}'>
								<ScrollViewer>
									<ItemsPresenter KeyboardNavigation.DirectionalNavigation='Contained'/>
								</ScrollViewer>
							</Border>
						</Popup>
					</Grid>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>

	<Style x:Key='Done' TargetType='RepeatButton'>
		<Setter Property='Focusable' Value='False'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='RepeatButton'>
					<Border Background='Transparent'><Border Height='4' Background='{StaticResource Hot}'/></Border>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>
	<Style x:Key='Left' TargetType='RepeatButton'>
		<Setter Property='Focusable' Value='False'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='RepeatButton'>
					<Border Background='Transparent'><Border Height='4' Background='{StaticResource Edge}'/></Border>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>
	<Style TargetType='Slider'>
		<Setter Property='Cursor' Value='Hand'/>
		<Setter Property='FocusVisualStyle' Value='{x:Null}'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='Slider'>
					<Track x:Name='PART_Track' Height='20'>
						<Track.DecreaseRepeatButton><RepeatButton Command='Slider.DecreaseLarge' Style='{StaticResource Done}'/></Track.DecreaseRepeatButton>
						<Track.IncreaseRepeatButton><RepeatButton Command='Slider.IncreaseLarge' Style='{StaticResource Left}'/></Track.IncreaseRepeatButton>
						<Track.Thumb>
							<Thumb>
								<Thumb.Template>
									<ControlTemplate TargetType='Thumb'>
										<Border x:Name='grip' Width='10' Height='20' Background='White'/>
										<ControlTemplate.Triggers>
											<Trigger Property='IsMouseOver' Value='True'><Setter TargetName='grip' Property='Background' Value='{StaticResource Hot}'/></Trigger>
											<Trigger Property='IsDragging' Value='True'><Setter TargetName='grip' Property='Background' Value='{StaticResource Hot}'/></Trigger>
										</ControlTemplate.Triggers>
									</ControlTemplate>
								</Thumb.Template>
							</Thumb>
						</Track.Thumb>
					</Track>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>

	<Style x:Key='Page' TargetType='RepeatButton'>
		<Setter Property='Focusable' Value='False'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='RepeatButton'><Border Background='Transparent'/></ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>
	<Style TargetType='ScrollBar'>
		<Setter Property='Width' Value='10'/>
		<Setter Property='MinWidth' Value='10'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='ScrollBar'>
					<Track x:Name='PART_Track' IsDirectionReversed='True'>
						<Track.DecreaseRepeatButton><RepeatButton Command='ScrollBar.PageUpCommand' Style='{StaticResource Page}'/></Track.DecreaseRepeatButton>
						<Track.IncreaseRepeatButton><RepeatButton Command='ScrollBar.PageDownCommand' Style='{StaticResource Page}'/></Track.IncreaseRepeatButton>
						<Track.Thumb>
							<Thumb>
								<Thumb.Template>
									<ControlTemplate TargetType='Thumb'>
										<Border x:Name='grip' Background='{StaticResource Edge}' Margin='2,2,2,2'/>
										<ControlTemplate.Triggers>
											<Trigger Property='IsMouseOver' Value='True'><Setter TargetName='grip' Property='Background' Value='{StaticResource Quiet}'/></Trigger>
											<Trigger Property='IsDragging' Value='True'><Setter TargetName='grip' Property='Background' Value='{StaticResource Hot}'/></Trigger>
										</ControlTemplate.Triggers>
									</ControlTemplate>
								</Thumb.Template>
							</Thumb>
						</Track.Thumb>
					</Track>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>

	<Style TargetType='TextBox'>
		<Setter Property='Background' Value='{StaticResource Ink}'/>
		<Setter Property='Foreground' Value='White'/>
		<Setter Property='CaretBrush' Value='White'/>
		<Setter Property='SelectionBrush' Value='{StaticResource Hot}'/>
		<Setter Property='BorderBrush' Value='{StaticResource Edge}'/>
		<Setter Property='Padding' Value='8,5,8,6'/>
		<Setter Property='FocusVisualStyle' Value='{x:Null}'/>
		<Setter Property='Template'>
			<Setter.Value>
				<ControlTemplate TargetType='TextBox'>
					<Border x:Name='frame' Background='{TemplateBinding Background}' BorderBrush='{TemplateBinding BorderBrush}' BorderThickness='1'>
						<ScrollViewer x:Name='PART_ContentHost'/>
					</Border>
					<ControlTemplate.Triggers>
						<Trigger Property='IsMouseOver' Value='True'><Setter TargetName='frame' Property='BorderBrush' Value='White'/></Trigger>
						<Trigger Property='IsKeyboardFocused' Value='True'><Setter TargetName='frame' Property='BorderBrush' Value='{StaticResource Hot}'/></Trigger>
					</ControlTemplate.Triggers>
				</ControlTemplate>
			</Setter.Value>
		</Setter>
	</Style>
</ResourceDictionary>";
}

} // namespace Octa
